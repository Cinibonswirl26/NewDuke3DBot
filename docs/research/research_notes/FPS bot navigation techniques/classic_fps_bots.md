# Classic FPS bot navigation (1996-2010): representations, link types, movement execution, stuck handling

Scope: navigation only (not aiming or combat). The aim is to compare these bots with the NewDuke3DBot design: a sampled node graph with typed links (walk, crouch, drop, jump, crouch-jump, swim, teleport, lift ride, door, switch/keycard, jetpack), each link proven by a replica of the player physics.

Source notes: most claims below come from primary source code that I downloaded and read directly, or from van Waveren's thesis (PDF downloaded and converted to text). Where a claim rests only on a search-engine summary because the page itself could not be fetched (403/503), it is marked "(search summary)".

---

## 1. Quake III Arena AAS (Area Awareness System)

### Takeaway
The Q3 bot's navigation is computed offline and exhaustively from map geometry, with no human input. The map is split into convex "areas" in which straight-line walking or swimming always works. Typed "reachabilities" between areas are each checked by tracing the player bounding box or by simulating the jump arc with the botlib's own copy of the player physics. Routing is a per-goal, cached, two-level (cluster/portal) flood over reversed reachabilities, with travel times in 1/100 s. At runtime each reachability type has its own movement routine, plus timeouts, a temporary "avoid this link" list, and blocked-by-entity handling. Doors and bars are not in the AAS: they are handled at runtime by disabling routing areas and pushing button/trigger subgoals onto a stack.

### Cited Findings
**Representation**
- AAS areas are "3D bounded hulls" with the property that "a player can move between any such two points by just walking or swimming along a straight line". Areas come from a BSP subdivision of the map, and convex open space satisfies the property. — [van Waveren 2001 thesis, §6.1–6.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- The thesis contrasts AAS with waypoints. With waypoints, "correctly determining if a point is reachable from a waypoint, or if a waypoint can be reached from a certain point, still involves complex and time consuming real-time calculations". With AAS, the bot "is also always in one of the areas", and inside an area navigation is trivial. — [thesis §6.1, §12.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Area flags: `AREA_GROUNDED`, `AREA_LADDER`, `AREA_LIQUID`, `AREA_DISABLED` ("area is disabled for routing when set") and `AREA_BRIDGE`. Area contents flags include water, lava, slime, cluster portal, teleporter, jump pad, `DONOTENTER` and `MOVER`, with the mover's model number packed in. — [aasfile.h](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/aasfile.h)
- Per-map statistics (P3 650 MHz): q3dm1 has 1714 areas (436 used for routing), 1970 reachabilities and compiles in 88 s. q3dm17 has 2690/544 areas, 2622 reachabilities, 56 s. The largest map, q3ctf2, has 10317/5230 areas, 28181 reachabilities and compiles in 948 s. The AAS was also used during Q3 development "to find places on a map where players could go, but were not supposed to go". — [thesis §18.3](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Known weakness: the BSP builder uses 32-bit floats, so "the BSP tree created for AAS can sometimes be inaccurate, which might eventually lead to navigation problems for the bot". The proposed fix is to build per-chunk BSPs on a grid. — [thesis §19.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)

**Reachability (link) types and how they are computed**
- Travel types in the released code: `TRAVEL_WALK`, `CROUCH`, `BARRIERJUMP`, `JUMP`, `LADDER`, `WALKOFFLEDGE`, `SWIM`, `WATERJUMP`, `TELEPORT`, `ELEVATOR`, `ROCKETJUMP`, `BFGJUMP`, `GRAPPLEHOOK`, `DOUBLEJUMP`, `RAMPJUMP`, `STRAFEJUMP`, `JUMPPAD` and `FUNCBOB`. `TRAVEL_INVALID` means "temporary not possible". The upper byte carries team flags (`TRAVELFLAG_NOTTEAM1/2`). — [aasfile.h](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/aasfile.h)
- Order of the reachability passes for each area pair (the first match wins and `continue`s): Swim, EqualFloorHeight, Step_Barrier_WaterJump_WalkOffLedge, Ladder, Jump. Grapple and WeaponJump (rocket/BFG) are optional. Then come the per-area WalkOffLedge pass and the entity-driven passes: JumpPad, Teleport, Elevator (func_plat) and FuncBobbing. — [be_aas_reach.c ~L4413–4471](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- Walk/crouch: adjacent areas whose floor faces meet at an edge. Step, barrier, ledge and water-jump links are found by taking a vertical plane through each unshared ground-face edge E1 and finding ground edges E2 of other areas on that plane:
  - height difference within the max step: walk;
  - up to the max barrier height: barrier jump;
  - lower than a step: walk-off-ledge. For a long drop, a player bounding box is traced from E1 to E2 to find obstacles.
  — [thesis §6.4](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Jump links: find the closest points on the ground edges of the two areas, check that there is a gap by tracing the bounding box down, then "the full player movement along the jump arch is predicted to see if the player would bump into any obstacles". If the gap is small, a walk-off-ledge link (run across) is made instead. — [thesis §6.4](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf). In code, `AAS_Reachability_Jump` calls `AAS_PredictClientMovement` (L2298), as do the jump-pad and weapon-jump passes. — [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- Jump-pad links are made "by predicting the player movement from the jump pad to where the player lands". Rocket-jump links are made only toward areas containing items and only from area centres, so that "a lot of" useless links do not slow routing. — [thesis §6.4](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Elevator (func_plat): at the top and bottom positions, nearby areas are found by tracing. Links go only "from areas nearby the bottom position towards areas nearby the top position". Bobbing platforms get links both ways between areas at both end positions. Teleport: every area inside the trigger brush links to the area of the destination entity. — [thesis §6.4](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf); [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c) (`func_plat` ~L2966, `trigger_teleport`/`target_teleporter`/`misc_teleporter_dest` ~L2739–2843, `trigger_push` ~L310)
- Cost of computing links: testing every area against every other is O(n²). Flooding through shared faces avoids that for most types, but "the 'jump' reachability is probably one of the most complex and time-consuming". Areas beyond the maximum jump distance or height are culled using area bounds. — [thesis §6.4](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf); `hordist > 2 * AAS_MaxJumpDistance(...)` cull in [be_aas_reach.c ~L3236](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)

**Physics replica and travel times**
- The botlib holds its own copy of the player physics, set from library variables: gravity 800, max velocity 320, crouch speed 100, swim speed 150, `phys_maxstep` 19, `phys_maxbarrier` 33, `phys_maxwaterjump` 18, `phys_jumpvel` 270, `phys_maxsteepness` 0.7, and fall-damage thresholds 40/60. — [be_aas_move.c `AAS_InitSettings` L79–114](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)
- `AAS_ClientMovementPrediction` (~L505) / `AAS_PredictClientMovement` (~L994) simulate player movement frame by frame. They stop on events such as `SE_HITGROUND`, `SE_HITGROUNDAREA`, `SE_HITGROUNDDAMAGE`, `SE_ENTERLAVA`, `SE_ENTERSLIME` and `SE_GAP`. — [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)
- "all travel times are in hundreth of a second". — [be_aas_reach.c L52](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c); "travel time in hundreths of a second = distance * 100 / speed". — [be_aas_route.c L50](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_route.c)
- Fixed start costs per link type (1/100 s): waterjump 400, teleport 50, barrierjump 100, startcrouch 300, startgrapple 500, startwalkoffledge 70, startjump 300, rocketjump 500, bfgjump 500, jumppad 250, aircontrolledjumppad 300, funcbob 300, startelevator 50, falldamage5 +300, falldamage10 +500. `rs_maxjumpfallheight` is 450. — [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)
- Travel-time formulas:
  - walk-off-ledge: `rs_startwalkoffledge + height*50/gravity`, plus fall-damage penalties;
  - jump: `rs_startjump + distance*240/maxwalkvelocity`;
  - elevator: `rs_startelevator + height*100/speed`;
  - grapple: `rs_startgrapple + length*0.25`.
  — [be_aas_reach.c ~L1574, L2345–2360, L3139, L3919](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)

**Routing**
- The thesis argues that Dijkstra and A* are "simply too slow" for 5000+ areas alongside a running engine. Instead it uses a two-level algorithm: clusters separated by portal areas. Portals are generated automatically ("Areas within door openings and windows are marked") or placed by hand with cluster-portal brushes. Each goal area gets an area cache (within its cluster) and a portal cache. Caches are computed lazily, only for goals actually used, by a breadth-first flood from the goal over *reversed* reachabilities. — [thesis §6.5](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Caches are stored per goal area, not per source area, because many goals (items) are fixed while the bot moves. When areas are disabled, for example closed bars, "all routing cache that in some way depends on these areas, has to be deleted". — [thesis §6.5, §14.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)

**Movement execution**
- Each frame the bot first checks whether it is standing on an elevator or bobbing platform and keeps using that reachability. If it is airborne, it runs special "airborne" code for the current link type. Otherwise it keeps the current reachability until it changes area, then picks a new one. The next area is chosen from the travel-time-to-goal of neighbouring areas, not taken directly from the route cache, "because the bot can decide to avoid certain areas". — [thesis §12.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Per-type executors exist: `BotTravel_Walk/Crouch/BarrierJump/Swim/WaterJump/WalkOffLedge/Jump/Ladder/Teleport/Elevator/FuncBobbing/Grapple/RocketJump/BFGJump/JumpPad`. Several also have a `BotFinishTravel_*` for the airborne or landing phase. — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- Elevator executor, from its comments: if on the plat, move to its centre and wait. If the elevator "isn't down", "this isn't a failure... just wait till the elevator comes down" (`MOVERESULT_WAITING`). Then walk to the bottom centre and ride. — [be_ai_move.c `BotTravel_Elevator` ~L2082](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- "Moving in a direction" mode (used in fights) does not use routing. It jumps onto barriers, and before jumping a gap "the jump is predicted… In case the bot would end up in lava, slime or a death pit the bot will not jump". — [thesis §12.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf). In code, `BotWalkInDirection` calls `AAS_PredictClientMovement` and refuses moves that would enter slime or lava or take fall damage. — [be_ai_move.c ~L1114–1185](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)

**Failure detection and avoidance**
- Per-link timeouts, `BotReachabilityTime` (seconds): walk, crouch, barrier jump, walk-off-ledge, jump, swim, waterjump and teleport 5; ladder 6; rocket and BFG jump 6; grapple 8; elevator, jump pad and func_bob 10. When the timer runs out, or the goal area or the bot's area changes, a new reachability is chosen. — [be_ai_move.c L2966 and ~L3240–3290](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- Avoid list (`#define AVOIDREACH`, on): every reachability chosen is added to an avoid list for `AVOIDREACH_TIME` 6 s. If the same one has been tried more than `AVOIDREACH_TRIES` (4) times within that window, it is skipped during selection. Also, "do not go back to the previous area if the goal didn't change", noted in the code as possibly "avoidance of local routing minima". — [be_ai_move.c L91–93, L744–800, L3311](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- `BotCheckBlocked` traces the bot's box 3 units ahead for entities (not world). If the bot is in an area with no reachability, it checks whether it is standing on an entity (`MOVERESULT_ONTOPOFOBSTACLE`). — [be_ai_move.c L1282](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- Game-side `BotAIBlocked` does the following:
  - if stuck in solid, it moves randomly (`BotRandomMove`);
  - if blocked by a BSP model it wants to activate, it finds the button or trigger to use;
  - otherwise it does "basic dynamic obstacle avoidance": sidestep, crouch if blocked at feet and head, flip direction on failure.
  `BotGetActivateGoal` follows `target`/`targetname` links from a blocking door to `func_button`/`trigger_multiple`, and disables the door's routing areas with `trap_AAS_EnableRoutingArea`. A route lookahead (`trap_AAS_PredictRoute`, "predict at most 100 areas or 10 seconds ahead") finds movers on the route *before* bumping into them. — [ai_dmq3.c L3814–4600](https://github.com/id-Software/Quake-III-Arena/blob/master/code/game/ai_dmq3.c)
- Thesis rationale: closed doors and bars are "not compiled into AAS as solid objects so the bot first assumes the bars are not there". A LIFO goal stack makes the bot press chained buttons in reverse order, because the bars close again after 4 s. Bars can be compiled into AAS as flagged areas so that they "define exactly the volume the bars occupy" and can be disabled exactly. — [thesis §14.1–14.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)

### Inferences
- AAS is the closest classic analogue to NewDuke3DBot. In both, links are typed and *proven* by an internal physics replica (`AAS_PredictClientMovement` ≈ `bot_sim`). The differences are that AAS areas are convex volumes rather than sampled nodes (so "within an area, straight line always works"), and that AAS's physics replica is a separate re-implementation of the game's pmove, not shared code. That means drift between the two was possible in principle.
- The robustness mechanisms are cheap and could be copied directly into a deterministic bot: per-link-type timeouts, a short avoid list with a try count, the no-backtrack rule and a lookahead for movers on the route. They need only integer time (game ticks) and fixed-order iteration.
- AAS covers lifts that are triggered by touch (func_plat) and movers bobbing on a timer. Doors and buttons are not baked in; they are handled reactively plus by route prediction. That matches Duke3D maps, where doors, lifts and keycards are sector effects that change at runtime.

### Gaps
- I did not read bspc (the AAS compiler) to confirm exactly how func_door brushes are treated at compile time. The thesis only says bars and doors are not solid in the AAS.
- `TRAVEL_DOUBLEJUMP`, `RAMPJUMP` and `STRAFEJUMP` exist in `aasfile.h`, but I did not confirm whether any pass creates them in the released code. Probably not: they are not among the passes listed in `AAS_ContinueInitReachability`.

---

## 2. Earlier and other Quake bots (Quake 1 / Quake 2): Reaper, Omicron, Frogbot, Eraser, Gladiator

### Takeaway
Quake 1 and Quake 2 bots learned the map while playing ("breadcrumb" or self-placed nodes: Reaper, Omicron, Eraser) or used hand-placed waypoint files (Frogbot "markers"). Reachability between nodes was either assumed from where the bot or player had actually walked, or edited in by hand, for example as one-way links for ledge jumps. Gladiator (Q2, van Waveren) was the testbed for the technology that became AAS.

### Cited Findings
- Omicron (Quake, QuakeC) "has no prior knowledge about the environment… The bot wanders around and drops bread crumbs or waypoints as it goes"; "a lot of locations are still hard to reach for the bot". The author says it is "much like a blind man exploring his surroundings with a stick". QuakeC could not support complex data structures. — [thesis §4.2.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Gladiator (Quake II): "Several new systems have been developed for the Gladiator bot. The Quake III Arena bot uses and builds upon a lot of technology that has first been developed for the Gladiator bot." — [thesis §4.2.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- Reaper bot (Steven Polge, 1996), per its own readme v0.7/0.8: "Bots build internal map of level as they play, and use it to roam around, go find weapons, hunt opponents". Roaming relies on "dynamically placed botpaths". "Loop detection and avoidance is implemented both for bots following the paths, and for routing updates." (search summary; the fetch returned 503) — [Reaper readme Reaprb80.txt](https://discmaster.textfiles.com/view/11997/IMG%2051%20Vol%205-8.iso/Goodies/More%20For%20Your%20Games/Quake/MODs/Reaper%20Bots/Reaprb80.txt). Captain Mellow's article classifies Reaper as "Roaming AI", where the bot places its own nodes and so works "only as well as the ai can explore a map" (search summary) — [Doomworld "mellow" articles](https://www.doomworld.com/mellow/articles.htm). This is contradicted by [Gizmodo](https://gizmodo.com/the-brief-and-bizarre-history-of-the-fps-bot-1771178721), which says Reaper followed human players' movements. The author's own readme is the stronger source.
- Eraser (Quake II, Ryan "Ridah" Feltrin): the readme says the bot "will learn the map as you play, so just make sure you move around if playing" (search summary) — [Eraser readme](https://discmaster.textfiles.com/view/22548/GAMBLERCD19.BIN/UTILS/3D/MODY/VIKING09.ZIP/Readmes/Eraser_readme.txt). Eraser and CRBot ship route tables per map, and "will learn the map without a route table, which will take a little longer" (search summary) — [dondeq2.com](https://dondeq2.com/2017/10/30/the-definition-of-a-quake-ii-bot/)
- Frogbot (Quake/QW, Robert "Frog" Field) uses pre-made per-map waypoint "markers" written by named waypoint authors. In the marker editor (v0.85 guide), markers are placed (impulse 119) and linked (impulse 131). Users are told to make two-way routes, not random links. Ledge jumps use "One Way Mode" from the source marker. "too many markers can cause bugs". (search summary) — [QuakeWorld.nu guide](https://www.quakeworld.nu/forum/topic/6615); [Frogbot readme](https://se.aminet.net/game/patch/frogbot.readme); a maintained fork is at [DrLex0/quake-frogbots](https://github.com/DrLex0/quake-frogbots)

### Inferences
- These bots never proved that a link was traversable. A link existed because a body had moved along it (learned) or because a human said so (markers). Their failures were missing links ("hard to reach places") and links that can only be crossed under some conditions, for example one-way drops, which authors had to flag by hand.

### Gaps
- I found no primary description of the internal node or route-table format of Eraser or Gladiator, nor of their stuck handling. Several archive pages returned 403 or 503.
- It is widely reported that Steven Polge (Reaper) went on to write the Unreal and UT bot AI. I did not verify this from a source fetched here, and the Gizmodo page was only seen as a search snippet.
- I found no source on Zeus, CRBot or ACE bot internals beyond names. One search hit shows Alien Arena's `acebot_nodes.c` exists, but I did not read it.

---

## 3. Half-Life 1 bots: HPB bot, PODBot/PODBot mm, YaPB, RCBot, JK_Botti, Sturmbot

### Takeaway
HL1 bots use waypoint graphs (≤1024 nodes in HPB) with per-node flags for crouch, jump, ladder, lift and door (and later button, double-jump, breakable, teleport and others). Routes are all-pairs (Floyd-Warshall) matrices or A*. Waypoints are hand-made, recorded automatically from human movement (JK_Botti), or, in recent YaPB, flood-generated by an "analyzer". Stuck handling is reactive and trace-based: a forward trace detects blocking, the bot tries jump, duck or strafe, and it reverses on ladders.

### Cited Findings
- HPB bot (botman) flags: `W_FL_CROUCH` "must crouch to reach this waypoint", `W_FL_LADDER`, `W_FL_LIFT` "wait for lift to be down before approaching this waypoint", `W_FL_DOOR` "wait for door to open", `W_FL_JUMP` "jump waypoint", plus item, team, sniper, prone and aiming flags. `MAX_WAYPOINTS` is 1024 and `REACHABLE_RANGE` is 400.0. — [HPB-bot waypoint.h](https://github.com/Bots-United/HPB-bot/blob/master/waypoint.h)
- JK_Botti waypoints:
  - Flags: `W_FL_CROUCH`, `W_FL_JUMP`, `W_FL_LADDER`, `W_FL_DOOR` ("wait for door to open") and `W_FL_LIFT_START` / `W_FL_LIFT_END`. The lift pair is a normal waypoint plus one path to the lift end; the old `W_FL_LIFT` flag is commented out. — [jk_botti waypoint.h](https://github.com/Bots-United/jk_botti/blob/master/waypoint.h)
  - Lift waypoint pairs are added automatically from lift entities (`WaypointAddLift(pent, start, end)`), and paths *to* a lift-end are forbidden except from its lift-start.
  - Waypoints are also added automatically at spawn objects (`WaypointAddSpawnObjects`).
  - Autowaypointing records a human's movement only when they are on the ground, on a ladder or underwater, and never while they ride a moving platform. Spacing is 200 units (65 on ladders). Extra "path-cut" waypoints are added where the route between existing waypoints is too long.
  - Routes come from a Floyd shortest-path matrix (`WaypointSlowFloyds`, computed incrementally and saved).
  — [jk_botti waypoint.cpp L491–670, L2382–2470, L2549–2990](https://github.com/Bots-United/jk_botti/blob/master/waypoint.cpp)
- JK_Botti stuck handling: `BotStuckInCorner` traces 45° left and right. `BotCantMoveForward` traces from eye and waist height. On ladders, "if (moved_distance <= 1) && (f_prev_speed >= 1.0)… the bot must be stuck, change directions". `BotUseLift` tracks whether the lift is moving from frame-to-frame movement distance. — [jk_botti bot_navigate.cpp L1438–1890](https://github.com/Bots-United/jk_botti/blob/master/bot_navigate.cpp)
- YaPB (descendant of PODBot; current master, so it may not reflect classic PODBot):
  - Node flags: `Button` "use a nearby button (lifts, doors, etc.)", `Lift` "wait for lift to be down before approaching this node", `Crouch`, `Ladder`, `DoubleJump` (one bot helps another), `Narrow`, plus game-goal flags.
  - Path flag `Jump` "must jump for this connection". Connection types: Outgoing, Incoming, Bidirectional, Jumping. Path-search types: Fast, Optimal, Safe, Diversity ("random heuristics for route variety").
  — [yapb inc/graph.h](https://github.com/yapb/yapb/blob/master/inc/graph.h)
- YaPB stuck detection: a rolling average of 2D speed is compared to a threshold while the bot "wants to move" (`move_speed_ > 20`). Once the time below threshold accumulates past a maximum, a stuck state is latched with an anchor position, and it is cleared when the bot "crawls clear of the stuck spot". If the blocker is breakable, the bot schedules shooting it "instead of stuck". If two bots are stuck together, one copies the other's goal. — [yapb src/navigate.cpp ~L640–1045](https://github.com/yapb/yapb/blob/master/src/navigate.cpp)
- YaPB collision response computes weights for Jump, Duck and Strafe from traces. Examples: +8 if it can jump up, +5 if the destination is ≥18 units higher, +25 for a free "lip" 30–50 units up (climbing out of a pit). Strafe direction is re-randomised every 0.55–0.85 s. — [yapb src/navigate.cpp `ComputeCollisionWeights` ~L1065](https://github.com/yapb/yapb/blob/master/src/navigate.cpp)
- YaPB auto-generation: a node "flooder (analyzer)" was backported from cs-ebot (PR #439). The Graph format arrived in YaPB 2.10 (search summary) — [yapb PR #439](https://github.com/yapb/yapb/pull/439); [YaPB graph-editing docs](https://yapb.readthedocs.io/en/latest/waypointing.html)
- RCBot2 (Source-engine successor of RCBot) waypoint flags include JUMP, CROUCH, UNREACHABLE, LADDER, OPENS_LATER, ROCKET_JUMP, DOUBLEJUMP, TELE_ENTRANCE, TELE_EXIT, WAIT_GROUND, LIFT, FALL, BREAKABLE and TELEPORT_CHEAT ("teleports bots to the next waypoint (cheat)"). — [rcbot2 bot_waypoint.h L132–170](https://github.com/rcbotCheeseh/rcbot2/blob/master/utils/RCBot2_meta/bot_waypoint.h)

### Inferences
- HL1 waypoint flags cover the same set of special links as NewDuke3DBot's typed links (crouch, jump, ladder, lift, door, button), but they are *asserted* by a human or recorder, not proven by simulation. Several flags exist only to patch around this, for example JK_Botti's lift-start/lift-end pair with forbidden incoming paths, RCBot's `UNREACHABLE` and `OPENS_LATER`, and the "TELEPORT_CHEAT" escape hatch.
- Autowaypointing from humans (JK_Botti) deliberately ignores movement on moving platforms, which is the same "don't learn from riding movers" problem a sampled graph faces.

### Gaps
- I could not fetch the PODBot mm or PODBot 2.6 sources (URL guesses failed). Classic PODBot's collision state machine, waypoint flags and its "follow user waypoint recording" are therefore described only through YaPB's modern code.
- I found nothing on Sturmbot or RCBot1 (`rcbotold`) internals. Their repositories exist ([APGRoboCop/rcbotold](https://github.com/APGRoboCop/rcbotold), per GitHub search) but I did not read them.

---

## 4. Unreal / Unreal Tournament bots (Steven Polge) and Pogamut research on UT2004

### Takeaway
Unreal bots navigate a graph of designer-placed `NavigationPoint`s joined by editor-built `ReachSpec`s. Each spec stores its length, the maximum collision radius and height it permits, `reachFlags`, and (in UE2) `MaxLandingVelocity`. Movers and special moves are wrapped in `NavigationPoint` subclasses whose script hooks run at path-following time: `SpecialHandling`, `SuggestMovePreparation`, `ProceedWithMove` and `SpecialCost`. Pogamut's research tooling on UT2004 found the graph often too sparse or wrong, and built three kinds of stuck detector and a navmesh.

### Cited Findings
- UE1 (UT 432 public headers) `EReachSpecFlags`: `R_WALK=1`, `R_FLY=2`, `R_SWIM=4`, `R_JUMP=8`, `R_DOOR=16`, `R_SPECIAL=32`, `R_PLAYERONLY=64`. A pawn's capability mask is built as `… + bCanOpenDoors*R_DOOR + bCanDoSpecial*R_SPECIAL + bIsPlayer*R_PLAYERONLY`. — [ut432pubsrc Engine/Inc/APawn.h](https://github.com/wrstone/ut432pubsrc/blob/master/Engine/Inc/APawn.h)
- UE2 (UT2004) `ReachSpec.uc` adds `R_LADDER=64`, `R_PROSCRIBED=128`, `R_FORCED=256` and `R_PLAYERONLY=512`. Fields: `Distance`, `Start`, `End`, `CollisionRadius`, `CollisionHeight`, `reachFlags`, `MaxLandingVelocity`, `bPruned`, `bForced`. — [UT2004 Engine/Classes/ReachSpec.uc](https://github.com/K-Adam/UT2004/blob/master/Engine/Classes/ReachSpec.uc)
- `LiftCenter`, on the mover:
  - `SpecialHandling` is "called by the navigation code when the next path has been found". It decides whether the lift must be triggered.
  - `SuggestMovePreparation` returns true if the pawn is already on the lift. Otherwise it re-attaches the LiftCenter to the lift (`SetBase(MyLift)`), and if the mover is interpolating or not at the right keyframe it calls `Controller.WaitForMover(MyLift)`.
  - `ProceedWithMove` checks `MyLift.KeyNum == Start.KeyFrame`.
  — [LiftCenter.uc](https://github.com/K-Adam/UT2004/blob/master/Engine/Classes/LiftCenter.uc)
- `LiftExit`: each exit has a `SuggestedKeyFrame`. The bot waits on the lift until it can reach the exit. `bLiftJumpExit` computes a jump off a moving lift with `JumpZ` plus the lift's velocity (`SuggestFallVelocity`). Teammates waiting for the same mover are serialised. — [LiftExit.uc](https://github.com/K-Adam/UT2004/blob/master/Engine/Classes/LiftExit.uc)
- `JumpDest` (base of JumpSpot) "specifies positions that can be reached with greater than normal jump". It stores `NeededJump[8]` and `CalculatedGravityZ[8]` for each upstream path. `SpecialCost` makes the path unusable if the pawn's `JumpZ/gravity` is below what is needed. `DoJump` and `SuggestMovePreparation` start the jump. — [JumpDest.uc](https://github.com/K-Adam/UT2004/blob/master/Engine/Classes/JumpDest.uc)
- `Door` NavigationPoint: `DoorTag` links it to its mover. `DoorTrigger` gives a "recommended trigger to use". `bInitiallyClosed` means "the initial position of the mover blocks navigation", and `bBlockedWhenClosed` means "don't even try to go through this path if door is closed". `MoverOpened()` and `MoverClosed()` toggle `bBlocked` at runtime. Shootable doors are handled in `SuggestMovePreparation`. — [Door.uc](https://github.com/K-Adam/UT2004/blob/master/Engine/Classes/Door.uc)
- `Bot.uc` path following and recovery:
  - The bot follows `RouteCache[]` from native `FindPathToward`, and skips ahead to `RouteCache[1]` or `[2]` when it has line of sight.
  - In `FindRoamDest`, when no anchor or path exists, it does random jumps (`NumRandomJumps`, "attempts to free bot from being stuck"). After more than 4, or in water, the bot suicides.
  - Soak mode (`bSoaking`) halts on "NO PATH AVAILABLE!!!", "STUCK IN ROAMING!" and "STUCK IN FALLBACK!", an automated test for navigation failures.
  - `AdjustAround` and `NotifyBump` sidestep other pawns.
  — [UT2004 UnrealGame/Classes/Bot.uc L122, L1876–1950, L2015–2090, L3569, L3684](https://github.com/K-Adam/UT2004/blob/master/UnrealGame/Classes/Bot.uc)
- Level-designer view (UnrealWiki mirror):
  - The editor has `PATHS BUILD` (with HIGHOPT and LOWOPT options), yet "It is highly recommended that you do the pathing manually".
  - "Bots assume they can walk, run, or jump anywhere in the network unless told otherwise".
  - Forced paths add links the builder misses; proscribed paths forbid them.
  - JumpSpot records whether "DoubleJumping, ImpactJumping or LiftJumping" is required, and also marks translocation destinations.
  - Don't place nodes above water.
  — [UnrealWiki Legacy:Bot Pathing](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Bot_Pathing.html)
- Pogamut 3 (Charles University) on UT2004:
  - Maps have "100 – 5000" navpoints. Navpoint types: JumpPad, Lift, Teleport, Door, PlayerStart. Link flags: Walk, Jump, Lift, Door, DoubleJump.
  - The planner is Floyd-Warshall (`FloydWarshallMap`), or UT2004's own planner with a limit of "Max 31 navpoints per path".
  - Three stuck detectors: `UT2004TimeStuckDetector(bot, 3000)` ("does not move for 3 seconds"), `UT2004PositionStuckDetector` (position history, minimum diameter), and `UT2004DistanceStuckDetector` (oscillating closer and farther "more than two times → STUCK").
  - The bundled path executor runs at a "frequency 4 Hz", "Works decently on non-complex maps" but "Has problems handling complex links".
  — [Pogamut 2013 Lecture 05 slides](https://diana.ms.mff.cuni.cz/pogamut_files/lectures/2012-2013/Pogamut_3-2013-Lecture-05-Slides-Navigation.pdf)
- Pogamut tutorials recommend marking a navpoint taboo for 60 s after a stuck event (search summary) — [Pogamut tutorial](https://diana.ms.mff.cuni.cz/maven-sites/pogamut/3.3.0/pogamut-ut2004/tutorials/ch05s04.html). A mailing-list report says some UT2004 navpoints point almost straight up, beyond double-jump height, which breaks Floyd-Warshall paths (search summary) — [pogamut-list 2011](https://artemis.ms.mff.cuni.cz/pipermail/pogamut-list/2011-April/003070.html). Pogamut built navmeshes for arbitrary UT2004 maps by combining UShock and Recast (search summary) — [Pogamut blog](https://pogamut.cuni.cz/main/tiki-print_blog_post.php?postId=46)

### Inferences
- Unreal puts mover logic *in the node* (LiftCenter, LiftExit, Door, JumpDest) and leaves the edge as a plain capability-flagged spec. This is a clean pattern for Duke3D lifts and doors: the link stores which sector or effector it depends on, and a per-type "prepare / proceed / wait" hook gates execution. NewDuke3DBot's typed link actions already resemble it.
- `ReachSpec.CollisionRadius/Height` plus `MaxLandingVelocity` are a cheap "proof summary": the builder records the largest body that fits and the landing speed. UT still trusted designer placement for anything unusual.
- UT2004's soak mode is the commercial precedent for headless sweeps that halt on navigation failure, like `tools/bottest/sweep.sh`.

### Gaps
- `beyondunreal.com` returned 403. I could not read the UnrealWiki pages on ReachSpec pruning, the maximum path length, or the translocator decision logic (`TranslocStart`/`TranslocDest`).
- The native `FindPathToward` and path-build code (C++ `UnPath.cpp`/`UnRoute.cpp`) was not read. GitHub search shows copies exist (e.g. RedPandaProjects/UnrealEngine `Source/Engine/Src/UnRoute.cpp`).

---

## 5. Doom-engine and Build-engine bots (ZDoom/Skulltag/Zandronum, Eternity, Duke3D dukebot and descendants, Shadow Warrior)

### Takeaway
Doom-family bots mostly have no navigation graph. ZDoom's Cajun bot reuses Doom's 8-direction monster chase logic with step, drop, ceiling and door checks. Zandronum has its own node-based bot code, known to be buggy. The original 1996 Duke Nukem 3D "AI player" (Ken Silverman's `computergetinput`) does a breadth-first search over *sectors* through red walls and steers at the midpoint of the next portal wall. It has crude height rules and no physics check, and it recovers from being stuck with timed jump, use and kick presses. It ran only in single-machine games, never across a network, and used the non-synchronized `totalclock`. Shadow Warrior shipped a port of the same code.

### Cited Findings
**Original Duke3D (1996) bot**
- The 1996 source (as preserved in chocolate_duke3D) has `computergetinput(snum, syn)` in `player.c`, with globals `searchsect[]`, `searchparent[]`, `dashow2dsector[]`, `goalsect`, `goalwall`, `goalsprite`, `goalplayer` and `clipmovecount`. — [chocolate_duke3D Game/src/player.c ~L4087–4450](https://github.com/fabiensanglard/chocolate_duke3D/blob/master/Game/src/player.c)
- The search is a BFS from the bot's sector over walls with `nextsector >= 0`. A neighbour sector is skipped in two cases:
  - its ceiling-to-floor gap at the wall midpoint is under `28<<8`, unless its lotag is 15–22 (elevator or door types);
  - its floor is more than `72<<8` above the current floor.
  When the goal sector is found, the code walks back up `searchparent` to the first sector on the path and aims at the midpoint of the shared wall. — [player.c ~L4255–4300](https://github.com/fabiensanglard/chocolate_duke3D/blob/master/Game/src/player.c)
- Stuck handling: each tick it calls `clipmove(...)` with the player's velocity (radius 164), retrying 24<<8 lower. On a hit it increments `clipmovecount`.
  - If the next sector's floor is within 24<<8 above, it jumps on the 4th consecutive bump (`bits 1<<0`).
  - If the ceiling is low, it crouches (`1<<1`).
  - It adds a wiggle strafe from a sum of sines of `totalclock+snum*13468`.
  - At `(count&31)==2` it presses Open/Use (bit 29). At `==17` it quick-kicks (bit 22).
  - After 32 bumps it drops `goalsect` and `goalwall`, which forces a re-search.
  — [player.c ~L4405–4447](https://github.com/fabiensanglard/chocolate_duke3D/blob/master/Game/src/player.c). Bit meanings are confirmed by NetDuke32's `macros.h` (`SK_JUMP 0`, `SK_QUICK_KICK 22`, `SK_OPEN 29`) — [NetDuke32 upstream](https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor) (local copy `source/netduke32/src/macros.h`)
- Bots ran only when `numplayers < 2`, i.e. a single machine with `ud.playerai` set. `computergetinput` fills the input FIFO for non-local players in `faketimerhandler` only in that branch. — [chocolate_duke3D Game/src/game.c ~L844–853](https://github.com/fabiensanglard/chocolate_duke3D/blob/master/Game/src/game.c)
- EDuke32's Duke3D tree keeps the `ud.playerai` flag (set from the command line) but no `computergetinput`. The AI-player code appears to have been dropped. — local EDuke32 source in this repo, `source/duke3d/src/cmdline.cpp` L594 and `game.h` L179 ([EDuke32 upstream](https://voidpoint.io/terminx/eduke32)); a grep for `computergetinput` finds nothing under `source/duke3d`.
- NetDuke32's `dukebot.cpp`, the base of this project (StrikerTheHedgefox's 2022–23 refactor of the original), adds the following to the BFS:
  - TROR (`yax_`) floor and ceiling heights;
  - locked-sector checks (`lotag & 16384`);
  - a jetpack-fuel exception to the 72<<8 rule;
  - search through SE7 teleporters ("Propagate search through teleporters? I think?");
  - a `DukeBot_CheckUsableSector` list of usable lotags (15–19, 21, 28, 30 for floors; 20, 22, 29 for ceilings; 23 swinging door).
  It also uses `seed_krand(&bot->rand)` in place of `totalclock`. Its networked bot code is disabled: `#if 0 // Old attempt to do dukebot AI serverside. Desynchronized.` — [NetDuke32 upstream](https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor) (local: oldest commit `b0d6482` `source/netduke32/src/dukebot.cpp` L249–500, L735–1060; `net_shared.cpp` L2484)
- Shadow Warrior's `jplayer.cpp` ("Copyright (c) 1996 by Jim Norwood") contains a near-identical `computergetinput` with the same `searchsect`/`searchparent` BFS. It is called only when `!CommEnabled`; the networked call is inside `#if 0`. — local EDuke32/VoidSW source `source/sw/src/jplayer.cpp` L410–760 and `source/sw/src/network.cpp` L1030–1062 ([EDuke32 upstream](https://voidpoint.io/terminx/eduke32))

**ZDoom / GZDoom Cajun bot (Martin Colberg 1999, then Randy Heit and Christoph Oelckers)**
- `DBot::Roam`: if `Reachable(dest)`, the bot faces it directly. Otherwise it uses Doom monster movement: 8 compass directions, `movecount`, `NewChaseDir` and `TryWalk`.
- `FCajunMaster::CleanAhead` rejects:
  - a solid wall or thing;
  - "doesn't fit" (ceiling−floor < height);
  - a floor more than `MAXMOVEHEIGHT` higher ("Too high wall");
  - a step above `MaxStepHeight`, though it sets `BT_JUMP` when the floor is "Jumpable";
  - standing over a drop greater than `MaxDropOffHeight`.
- Blocked by a line special, the bot tests `P_TestActivateLine` for Use or Push, checks keys for locked doors, and presses Use.
- Randomness comes from named `FRandom` streams (`pr_botopendoor`, `pr_bottrywalk`, `pr_botnewchasedir`, `pr_botmove`).
— [GZDoom src/playsim/bots/b_move.cpp](https://github.com/ZDoom/gzdoom/blob/master/src/playsim/bots/b_move.cpp)

**Skulltag / Zandronum**
- Skulltag and Zandronum use their own from-scratch bot code, not ZDoom's Cajun bots (forum claim, search summary) — [ZDoom forum TDBots thread](https://forum.zdoom.org/viewtopic.php?p=1151989). A "Bot Node Overflow" crash has existed since Skulltag 97D and was thought to be inherent to the design (search summary) — [Zandronum tracker #2692](https://zandronum.com/tracker/view.php?id=2692)

**Eternity Engine**
- Ioan Chera's AutoDoom (Eternity-based) has bot source files `source/autodoom/b_botmap.cpp/.h` and `b_botmaptemp.cpp` (GitHub code search). The name suggests a navigation map generated from level geometry, but I could not read the files. — [ioan-chera/AutoDoom](https://github.com/ioan-chera/AutoDoom)

### Inferences
- The 1996 dukebot treats a *sector* as the navigation node and a *red wall* as the link. That fails exactly where Duke3D sectors are not convex or walkable as a unit: large sectors with internal sprites or blocking walls, sloped sectors, ledges inside one sector, or a gap between two red walls that is crossable only by a jump. Its only "proof" of a link is two static height thresholds, and recovery is blind timed key presses. NewDuke3DBot's sampled nodes and simulated links address precisely these gaps.
- The original Duke and Shadow Warrior bots never had to be lockstep-deterministic: they ran only offline, and the Duke one reads `totalclock`. NetDuke32's comment shows that the first attempt to run them in a netgame desynced. So there is no Build-engine precedent for deterministic networked bots. NewDuke3DBot (computed on every peer in `G_DoMoveThings`) is in new territory.
- ZDoom is the main lockstep (peer-to-peer) Doom port with bots. Its bot code draws only from named `FRandom` streams, the same mechanism its play simulation uses for demo and netgame sync, so it is the closest precedent for deterministic bots. I did not confirm from source that Cajun bot thinking runs on every peer in netgames.

### Gaps
- Odamex bots: I found no source. Odamex may not have had bots in the period; unverified.
- I found no bots for Blood (original or NBlood), nor any other Build-engine bot beyond the Duke and Shadow Warrior AI players. I did not check Rednukem or xDuke specifically for retained `computergetinput`.
- I could not read Eternity/AutoDoom's `b_botmap` or Zandronum's bot node code.

---

## 6. Which systems achieved notably reliable navigation, and why

### Takeaway
Quake III's AAS is the standout. Its reliability comes from (a) exhaustive offline computation of every reachability from geometry, needing no human, (b) verifying non-trivial links by simulating the player with a physics replica, (c) convex areas that make within-area movement trivially safe, and (d) cheap runtime guards: timeouts per link type, temporary avoidance of failing links, and a lookahead for doors and movers on the predicted route. Unreal's bots were reliable on shipped maps because designers placed and tuned the nodes and wrapped movers in special-purpose nodes. Waypoint bots were only as good as their waypoint files. Graphless Doom and Build bots were the weakest.

### Cited Findings
- van Waveren's conclusion: "all the information a bot needs in order to navigate and find routes through an arbitrary polygonal environment can be (pre) calculated in a relatively short time, without the need for human intervention… This is an advantage over the commonly used waypoint systems. These systems are usually harder to create… and often require human intervention in order to optimize them." — [thesis §19.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- AAS compile times of seconds to minutes per map are "typically faster than a human player can completely learn how to navigate a specific map". It handled q3ctf2 (5230 routing areas, 28181 reachabilities). — [thesis §18.3](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- AAS's admitted weak spots: float round-off in the BSP for huge or degenerate maps ([thesis §19.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)), and dynamic obstacles (doors, bars) that are not compiled in, so the bot "first (literally) walk[s] into a door and then go[es] for the button" unless route prediction catches it ([thesis §14.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)).
- Unreal: designers were advised to path by hand rather than trust the auto-builder ([UnrealWiki Bot Pathing](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Bot_Pathing.html)). Pogamut found UT2004 graphs sometimes sparse or wrong and its executor weak on "complex links" ([Pogamut slides](https://diana.ms.mff.cuni.cz/pogamut_files/lectures/2012-2013/Pogamut_3-2013-Lecture-05-Slides-Navigation.pdf); [pogamut-list](https://artemis.ms.mff.cuni.cz/pipermail/pogamut-list/2011-April/003070.html)).
- Learned or breadcrumb graphs (Omicron, Reaper, Eraser) leave "a lot of locations… still hard to reach" ([thesis §4.2.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)), working "only as well as the ai can explore a map" (search summary, [Doomworld mellow](https://www.doomworld.com/mellow/articles.htm)).

### Inferences
**Lockstep and determinism relevance**
- Q3, UT and HL1 are client-server: bots run only on the server, so none of them needed cross-machine determinism. All use floats freely, wall-clock time (`AAS_Time()`, `MoveTimer`) and unsynchronised randomness. Their *runtime* mechanisms (timeouts, avoid lists, taboo sets, random unstick jumps) must be ported with game-tick counters and the bot's own seeded RNG.
- Q3 and UT avoid any risk of non-identical nav builds because the nav data is computed offline (bspc `.aas` files, editor-built paths saved in the map) and shipped. A lockstep bot that builds its graph at load time on every peer, as NewDuke3DBot does, must keep the build integer-only and order-stable. Alternatively it could checksum the built graph across peers. That safeguard is my suggestion; no classic bot did it.

**Lessons that transfer to NewDuke3DBot's design**
- Prove every non-walk link with the physics replica. This is AAS's key strength, and NewDuke3DBot already does it.
- Give each link type its own executor with an airborne/landing phase.
- Give each link type a timeout, and keep a short per-bot avoid list with a try count, plus a no-immediate-backtrack rule.
- Look ahead along the planned route for doors, lifts and switches before reaching them, as Q3 `AAS_PredictRoute` and UT `SuggestMovePreparation` do.
- When gated areas change, disable or enable them in routing and invalidate the dependent caches.
- Keep a LIFO subgoal stack for chained switches.
- Run automated soak tests that halt and log on "no path" or "stuck", as UT2004 `bSoaking` did.

### Gaps
- I found no quantitative comparison (e.g. stuck rates) across these bots. Reliability judgements above rest on the authors' own statements, designer guidance and research-group notes, not on measurements.
