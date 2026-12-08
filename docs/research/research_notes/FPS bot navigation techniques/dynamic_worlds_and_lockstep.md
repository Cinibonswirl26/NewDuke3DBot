# Navigating dynamic worlds (movers, doors, switches, other agents) and deterministic pathfinding in lockstep games

Scope: techniques for (a) moving platforms, lifts, trains, doors, switches and state-dependent geometry, (b) multi-agent avoidance and contention, (c) deterministic pathfinding in lockstep multiplayer. Everything is read with one target in mind: a Duke Nukem 3D (Build engine, NetDuke32 fork) deathmatch bot. The bot uses integer math, must run identically on every peer of a lockstep netgame, and has up to about 16 players.

Method note: the Quake III botlib and game-AI code was read directly from id Software's GPL source release. J.M.P. van Waveren's thesis text was read from a local copy of the PDF. The Silver (2005) paper and Emerson's Game AI Pro chapter were read in full as PDFs. Other items come from fetched pages or, where marked, from search-result excerpts only.

---

## 1. Moving platforms, elevators, trains and doors in bot navigation (Quake 3 AAS, Unreal, Source/NextBot, Recast/Unity/Unreal navmesh)

### Takeaway
Every shipped FPS bot reviewed handles movers the same way. The static graph carries a special link type that names the mover, and the link stores the mover's endpoint poses. At run time a small state machine moves the bot to the link start and waits there (reported as "waiting", not as a failure) until the mover's live pose matches the boarding pose. The bot then steps to the platform centre, rides, and steps off at the exit. Nobody plans over the mover's motion in time. Navmesh engines (Unity, Unreal, Recast) have no first-class answer: users either fake it with off-mesh links plus a script or turn the agent off for the ride.

### Cited Findings

**Quake III Arena (AAS botlib): elevator links, func_bobbing links, waiting logic**
- Q3 creates `func_plat` (elevator) reachabilities at AAS compile time. The code reads the entity's `lip` (default 8), `height` (default: the model's vertical extent minus the lip) and `speed` (default 200). It computes the top pose `pos1` (entity origin) and the bottom pose `pos2 = pos1 - height`. It then samples 8 perimeter points plus the centre, 16 units above the platform bottom, to find adjacent walkable areas. The function's own comment says "this is very game dependent.... :(". — [be_aas_reach.c, AAS_Reachability_Elevator](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- Each elevator reachability links a grounded area near the bottom to a grounded area near the top. It stores the mover's identity and geometry inside the link: "the facenum is the model number", "the edgenum is the height". Its cost is `traveltime = rs_startelevator + height * 100 / speed`, a fixed start cost plus the ride time. No link is made if one already exists between the two areas or if the start point is inside the elevator's bounding box. — [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- van Waveren's thesis: "'elevator' reachabilities are only created from areas nearby the bottom position towards areas nearby the top position", because "an elevator goes up automatically when a player is standing on top of it." Downward travel uses ordinary walk-off or fall links. — [van Waveren, *The Quake III Arena Bot*, TU Delft MSc thesis, 2001, §6 (mirror)](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- `func_bobbing` (continuously oscillating platform) reachabilities, `TRAVEL_FUNCBOB`, pack both end positions on the movement axis into the link: `edgenum = (move_start[axis] << 16) | move_end[axis]` and `facenum = (spawnflags << 16) | modelnum`. They are made in both directions, but the code comment says "only go up with func_bobbing entities that go up and down". The cost is a constant `rs_funcbob`. — [be_aas_reach.c, AAS_Reachability_FuncBobbing](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- Run-time elevator use (`BotTravel_Elevator`) works like this:
  - If the bot is on the plat, it moves to the plat centre and then to the end point once it is vertically close to it.
  - If it is not on the plat, it checks `MoverDown()`, which is true when the top of the plat model is below the reachability start point.
  - If the elevator is not down, the bot walks toward the reachability start and returns `RESULTTYPE_ELEVATORUP` with `MOVERESULT_WAITING`. The code comment reads "this isn't a failure... just wait till the elevator comes down".
  - `BotOnMover` decides "standing on it" by tracing a 32x32x16 box 72 units downward and comparing the hit entity's model number with the link's model number.
  - — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- `BotTravel_FuncBobbing` waits the same way, but tests the platform's live origin against the boarding pose: if `|bob_origin - bob_start| > 16`, it returns `RESULTTYPE_WAITFORFUNCBOBBING` ("this isn't a failure... just wait till the func_bobbing arrives"). It then walks to the platform centre and, on the platform, waits until it is near the far end. — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- Every movement frame the bot first checks whether it is standing on an elevator or bobbing platform. If it "accidentally ended up on the moving object", it looks up a reachability for that mover (`AAS_NextModelReachability` finds links by model number) and uses the specialised code. — [van Waveren thesis §12](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf); [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c); [be_aas_route.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_route.c)
- The thesis is explicit that only *fixed* geometry is compiled into AAS. "The dynamic objects are entities ... other players, doors, elevators, bridges etc. The presence or absence of such objects within the areas of AAS can be an obstacle to the bot." — [van Waveren thesis §14.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)

**Unreal Engine 1 and 2 (UT, UT2003/2004): LiftCenter and LiftExit**
- Two special NavigationPoints describe a lift. A `LiftExit` marks where a bot stands before or after the ride, about 16 units from the lift edge, one near each mover keyframe. A `LiftCenter` marks where it stands while riding. Both carry a `LiftTag` equal to the mover's Tag. The bot goes to the ground-floor LiftExit, then to the LiftCenter, "ride[s] the lift until it stops and then move[s] to the LiftExit on the first floor". — [Unreal Wiki: Legacy:Pathing Lifts](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Pathing_Lifts.html)
- `LiftExit.SuggestedKeyFrame` "should be set to match the Mover's corresponding keyframe. Failing to set this value can cause issues with bot navigation." Each exit is tied to a mover keyframe, the same idea as Q3's stored top and bottom poses. — [UnrealWiki: LiftExit](https://beyondunrealwiki.github.io/pages/liftexit.html)
- `LiftCenter` uses three hooks:
  - `SpecialHandling(Pawn)` is "called by the navigation code when the next path has been found ... Here, we check if the mover needs to be triggered".
  - `SuggestMovePreparation` checks "if mover is positioned to allow Pawn to get on".
  - `ProceedWithMove` checks whether the mover is "at appropriate location/keyframe ... If mover is not operating, get bot to start it."
  - It also has `LiftTrigger` and `RecommendedTrigger` (the trigger the bot should use) and `MaxDist2D`.
  - — [UnrealWiki: LiftCenter](https://beyondunrealwiki.github.io/pages/liftcenter.html)
- Epic's guidance:
  - "Do not use [BumpOpenTimed] for lifts! Bots misinterpret movers that are BumpOpenTimed as being doors."
  - "Bots will also understand triggered lifts (TriggerOpenTimed, TriggerToggle, etc.) ... for certain complex situations, such as when a delayed dispatcher is used to control the lift, bots may need a hint" (`LiftTrigger`).
  - `MaxDist2D` "defaults to 400 world units", and `MaxZDiffAdd` allows the bot to wait below the lift.
  - In other words, the mover's *trigger behaviour class* tells the bot what kind of link it is.
  - — [Unreal Wiki: Legacy:Pathing Lifts (quoting Epic's "Adding Support for Lifts")](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Pathing_Lifts.html)

**Source engine (L4D and NextBot nav mesh)**
- In L4D only the elevator floor should be the `func_elevator`, so the nav generator sees the inside as walkable. The designer must "put the elevator in each position it can be in", mark it walkable and build incremental nav, so nav areas exist at each stop. A talk-page comment reports that a top-to-bottom connection "never registered" despite several tutorials. — [VDC: L4D Level Design/Elevators](https://developer.valvesoftware.com/wiki/L4D_Level_Design/Elevators); [Talk page](https://developer.valvesoftware.com/wiki/Talk:L4D_Level_Design/Elevators) (search excerpts only)

**Navmesh engines (Unity, Unreal, Godot, Recast)**
- Common Unity advice for a lift: bake the lift floor as static navmesh, *disable the NavMeshAgent while riding*, move it by script, and re-enable it at the destination. The drawback is that the character cannot move freely during the ride. — [Unity Discussions 130456](https://discussions.unity.com/t/navmesh-and-moving-ground-platform-130456/130456) (search excerpt)
- An alternative treats the elevator as an off-mesh link: the agent waits until the platform is in position before entering, then waits again before the second link. — [Unity Discussions 166718](https://discussions.unity.com/t/ai-on-dynamic-navmeshes-and-moving-platforms-drawbridges-elevators-monorail-trains-etc/166718) (search excerpt)
- A Godot answer describes the same state machine: go to the link start, suspend normal pathfinding while remembering the target, wait for the platform, ride, exit, continue. — [Godot forum 45444](https://forum.godotengine.org/t/pathfinding-with-elevator-platform/45444) (search excerpt)
- Moving a Unity NavMeshSurface at run time is treated like teleporting it, which can confuse agent avoidance. — [Unity Discussions 649700](https://discussions.unity.com/t/navmesh-links-on-a-moving-object/649700) (search excerpt)
- An Unreal workaround adds an invisible mesh at the elevator's destination that generates navmesh only when the lift arrives. — [Unreal forums 1966075](https://forums.unrealengine.com/t/nav-mesh-on-moving-platform/1966075) (search excerpt)

### Inferences
- The consensus pattern maps directly onto Build-engine movers. A Duke lift link should store the mover's sector or SE index and the two endpoint z values, like Q3's `facenum` (model) and `edgenum` (height). The executor should check the *live* mover pose against the boarding pose every tick (Q3's `MoverDown`, Unreal's `SuggestMovePreparation`), go to and hold at the link start while waiting, and report "waiting" rather than "stuck" to the stuck detector. Q3's split between WAITING and failure in the move result is worth copying so waits are not counted as STUCK events.
- Q3 makes lift links in the *up* direction only and leaves *down* to fall links. That works because Q3 plats rise when stepped on. Duke lifts usually need a Use press and can be called from either level, so both directions need links. Unreal's per-keyframe LiftExit (one exit per stop) is the closer analogue.
- Unreal's lesson that "trigger behaviour decides the link type" applies to Duke's sector lotags and SE types. Lifts that auto-cycle, Use-activated doors, switch-triggered (activator) doors and keycard doors each need a different executor, and misclassifying one (Unreal's BumpOpenTimed lift) makes the bot misbehave.
- Subway trains (SE 6/14) and rotating sectors (SE 0/1) are the Duke cases that resemble `func_bobbing`: periodic motion with no rider control. Q3's approach (wait until the mover's origin is within 16 units of the boarding pose, then step on) is the minimum. Because Duke's mover motion is integer and deterministic, the bot could go further and *predict* the next arrival tick (see section 2).
- Navmesh tooling (Unity/Unreal/Recast) offers nothing better than "off-mesh link plus script". No industrial pattern for moving local-space navmesh was found, so there is nothing to borrow there.

### Gaps
- No primary source was found on how Valve's NextBot code (TF2 or L4D2 survivor bots) rides elevators at run time. Only the level-design side is documented on the VDC pages.
- No primary documentation was found for Recast/Detour "local-space navmesh on movers". The Unity, Unreal and Godot material is forum posts, read only as search excerpts.
- How Q3 bots handle *riding down* a func_plat (as opposed to falling off it) was not traced. The code shows only bottom-to-top elevator links.

---

## 2. Time-dependent and state-dependent pathfinding (time-expanded graphs, SIPP, switch/door and key/door state search)

### Takeaway
There are three families:
1. **Time-expanded or space-time search** (Silver's CA*, SIPP). It is exact for known moving obstacles, and SIPP shrinks the time axis to a few "safe intervals" per location.
2. **State-layered search** (inventory-aware pathfinding). The search state is (position, keys or switch states). It is exact but exponential in the number of items, so it needs pruning.
3. **The pragmatic game approach** (Q3). Doors are temporarily removed from the graph, and the bot pushes "activate button X" subgoals onto a LIFO stack, found either by bumping into the door or by scanning the predicted route ahead.

Q3 shows that approach 3 is enough for a shipped FPS bot, and its weaknesses (timed doors closing, re-bumping) are documented.

### Cited Findings

**Space-time search and SIPP**
- Silver's Cooperative A* (CA*) searches "three dimensional space-time". The action set includes a *wait* move "to enable it to remain stationary". A simple reservation table is "a 3-dimensional grid (two spatial dimensions and one time dimension)", sparsely stored as a hash on (x, y, t). — [Silver, "Cooperative Pathfinding", AIIDE 2005](https://ojs.aaai.org/index.php/AIIDE/article/view/18726)
- SIPP (Phillips & Likhachev, ICRA 2011, pp. 5628–5635) observes that "the number of safe time intervals in a configuration is finite and generally very small". It searches over (configuration, safe interval) states instead of (configuration, time), keeps the optimality and completeness of full space-time planning, and runs much faster in simulations with up to 200 dynamic obstacles. — [CMU RI: SIPP](https://www.ri.cmu.edu/publications/sipp-safe-interval-path-planning-for-dynamic-environments) (abstract via search excerpt)
- There are follow-ups: an anytime SIPP (Narayanan, Phillips, Likhachev, IROS 2012) and SIPP with acceleration and deceleration constraints (Ali & Yakovlev, 2023). — [CMU RI: Anytime SIPP](https://www.ri.cmu.edu/publications/anytime-safe-interval-path-planning-for-dynamic-environments); [arXiv 2302.00776](https://arxiv.org/abs/2302.00776) (search excerpts)

**Inventory-aware (key/door) search**
- Inventory-aware pathfinding: the agent's inventory is part of the search state. Aversa, Sardina and Vassos extend Jump Point Search to InvJPS, which "preserves JPS's optimality guarantees in inventory-based game maps", tested on game maps "augmented with doors and keys" (AIIDE). — [arXiv 1607.00715](https://arxiv.org/abs/1607.00715); [AAAI AIIDE](https://ojs.aaai.org/index.php/AIIDE/article/view/12781) (search excerpts)
- Aversa's blog describes keys and switches as portals into "a different map in which the corresponding door doesn't exist anymore". Each item combination is a layer, so goals become multi-valued (the same 2D position in every layer). It also warns that "the heuristic does not take into account keys and doors", so A* gets pulled the wrong way when the goal needs a key. — [Aversa: Inventory-Aware Pathfinding, Part 1](https://davideaversa.it/blog/inventory-aware-pathfinding/) (search excerpt)
- State count grows exponentially with items. A follow-up says a weak-pruning search "can barely solve problems with more than 2-3 items on the map" and proposes pre-pruning "probably unnecessary" keys. — [Game Developer: improve inventory-aware pathfinding with map preprocessing](https://gamedeveloper.com/programming/improve-inventory-aware-pathfinding-with-map-preprocessing) (search excerpt)

**Quake III: doors, buttons and route prediction**
- Q3's door and button "puzzle" AI is described in detail in the thesis:
  - Doors and bars are not compiled as solid, so the bot first assumes they are open, walks there and bumps into them.
  - It then looks up the door's `targetname` to find the button(s) or trigger(s).
  - It *disables the routing areas the bars occupy* so it can tell that a button behind those same bars is unreachable.
  - All routing cache that depends on those areas must then be deleted.
  - Because the bars "close automatically 4 seconds after being opened", a memoryless bot "will loop forever". The fix is a LIFO goal stack of button subgoals, so buttons are pressed in reverse discovery order.
  - — [van Waveren thesis §14.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- The thesis also says that "Walking into the bars, and then at the last minute figuring out how to open them does not look very good". It recommends predicting the route and checking for areas flagged as containing doors or bars *before* reaching them. — [van Waveren thesis §14.2](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf)
- In code, the activate goal and route prediction work as follows:
  - `bot_activategoal_t` holds the button goal, a `shoot` flag and target (for shootable buttons), and `areas[MAX_ACTIVATEAREAS]`, the "routing areas disabled by blocking entity". It is chained as a stack (`next`).
  - `BotEnableActivateGoalAreas` calls `trap_AAS_EnableRoutingArea` on those areas.
  - `BotGetActivateGoal` handles doors with health ("the door must be shot to open") and doors that start open ("just wait for the door to return"). It follows `target_relay` and `target_delay` chains ("allow tree-like activation").
  - `BotAIPredictObstacles` "predict[s] at most 100 areas or 10 seconds ahead" along the route, using `RSE_ENTERCONTENTS` to stop when the route enters mover areas. Its comment reads "BotGetActivateGoal already checks if the door is open or not".
  - — [ai_dmq3.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/game/ai_dmq3.c); [ai_main.h](https://github.com/id-Software/Quake-III-Arena/blob/master/code/game/ai_main.h)
- `AAS_EnableRoutingArea` toggles an `AREA_DISABLED` flag and, if the status changed, calls `AAS_RemoveRoutingCacheUsingArea`. This is the conditional-edge mechanism plus cache invalidation. Separately, per-query *travel flags* (`travelflagfortype[TRAVEL_ELEVATOR] = TFL_ELEVATOR`, and so on) let a caller exclude whole link types from a search. — [be_aas_route.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_route.c)
- Unreal's LiftCenter `LiftTrigger` hint covers the case where the trigger cannot be inferred (for example "a delayed dispatcher"). This is a designer-supplied switch→mover edge. — [Unreal Wiki: Legacy:Pathing Lifts](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Pathing_Lifts.html)

### Inferences
- **Duke keycards fit layered search well.** There are only three key colours, so (node, keymask) is at most 8 layers. Unlike the general inventory problem, that is cheap enough to search exactly, with lazy layer expansion: a node is only duplicated into a layer once a key pickup is on the frontier. Switch states (activator/lotag channels) do not fit as well. They are many, toggle, and can time out (Q3's 4-second bars), which is the case Aversa reports blowing up. For those, Q3's approach (the door link is conditional, the planner treats it as passable at a cost that includes the switch detour, and the executor pushes a switch subgoal) is the proven design.
- **Precomputed switch→door relations.** Q3 resolves door→button through the map's target/targetname at run time. In Build the equivalent is lotag/hitag channel matching (activators, master switches, SE hitags), which can be fully resolved at map load into "link L opens when switch S is used". A* can then cost a closed door as `cost(walk to S) + cost(S to door)` instead of bumping into it.
- **Predict, don't bump.** Q3's `BotAIPredictObstacles` (look up to 100 areas or 10 s ahead for door areas) is the fix for the "walk into the door, then go for the button" look the thesis calls unintelligent. With a typed nav graph this is just a scan of the planned path's links for door, lift or switch types.
- **Timed doors need a time model.** A Duke door that auto-closes (sector lotag doors with a close delay) is exactly a SIPP "safe interval": passable in [t_open, t_open + delay). Because NetDuke32's mover timers are synchronized integers, the bot can compute whether it reaches the door before it closes (travel ticks versus remaining open ticks). If not, the push-switch subgoal must be timed or re-planned. This is a cheap, local use of SIPP: per-link intervals checked at plan or execute time, not a full space-time search.
- **Periodic movers (trains, rotating sectors) are deterministic schedules.** In a lockstep game a train's future pose is a pure function of synchronized state. A SIPP-style "earliest arrival time at link start, then wait until the next boarding window" gives an exact link cost (`walk time + wait until next arrival + ride time`). That beats a fixed `rs_funcbob` constant.
- **Cache invalidation matters.** Q3 deletes all routing cache through a disabled area. Any cached distances or cost fields in the Duke bot that assume a door state must be invalidated when the bot changes its view of that door, or the bot will loop.

### Gaps
- The SIPP and InvJPS papers themselves were not read in full. Their descriptions above come from abstracts and secondary summaries.
- No published game-industry source was found that models *timed* doors (auto-close) inside the pathfinder rather than in the executor. That idea is my inference from SIPP.
- No source was found on how Unreal bots handle switch-opened doors beyond lifts (UE2 had `Door` NavigationPoints with trigger references, but the UDN page returned 403).

---

## 3. Multi-agent avoidance and contention (RVO/ORCA, Detour crowd, steering, reservation tables, FPS bumping and deadlock)

### Takeaway
The research algorithms all use floats:
- ORCA/RVO2: a per-neighbour half-plane and a small LP.
- DetourCrowd: sampled velocity obstacles plus separation.
- Cooperative A*: space-time reservations.

Shipped FPS bots instead use cheap reactive handling: trace ahead, sidestep, and remember failing links. Silver's paper gives the best evidence on the failure modes: Local-Repair A* produces bottleneck cycles and needs noise to escape, while windowed cooperative search with *rotating priority* resolves bottlenecks. Factorio shows how to fold other units into path *cost* deterministically.

### Cited Findings

**Cooperative A* and reservation tables (Silver 2005)**
- Local Repair A* (LRA*) ignores other agents except neighbours and replans when "about to move into an occupied position". "Cycles are possible (and indeed common)". The common fix raises an "agitation level" each forced reroute and adds random noise to the heuristic. "If bottlenecks occur in crowded regions, they may take arbitrarily long to be resolved", which is "perceived as unintelligent". — [Silver 2005](https://ojs.aaai.org/index.php/AIIDE/article/view/18726)
- After each agent plans, CA* marks its route into a reservation table, and "entries in the reservation table are considered impassable and are avoided during searches by subsequent agents". Decoupled greedy planning "will not be able to solve certain classes of problem" and is "sensitive to the ordering of the agents". — [Silver 2005](https://ojs.aaai.org/index.php/AIIDE/article/view/18726)
- WHCA* fixes three issues:
  1. Agents that park on their goal block corridors, so the search continues after arrival.
  2. Fixed priority order is fragile, so it "dynamically var[ies] the agent order, so that every agent will have the highest priority for a short period of time".
  3. Full-depth search is expensive, so cooperative search is limited to a window `w`, with a terminal edge whose cost is the abstract distance at depth `w`.
  - The abstract distance comes from Reverse Resumable A* (RRA*), a backward A* from the goal that is resumed on demand.
  - — [Silver 2005](https://ojs.aaai.org/index.php/AIIDE/article/view/18726)
- Results on a 32x32 maze grid with 20% obstacles:
  - With 100 agents, LRA* fails for about 20% of agents, while WHCA* with window 16 fails for "under 2%".
  - LRA* paths were more than twice the optimal lower bound, against about 20% over for CA* and HCA*.
  - LRA* produced "more than 10 times" the cycles (WHCA* averaged at most 1.5 cycles per agent).
  - Staggered windows mean "only 2n/w searches need be performed per turn".
  - Guidance: "the window size should be set to the duration of the longest predicted bottleneck."
  - Silver notes that the method generalises beyond grids and that "reserving mesh intersections may be more appropriate".
  - — [Silver 2005](https://ojs.aaai.org/index.php/AIIDE/article/view/18726)

**ORCA/RVO2 and DetourCrowd**
- ORCA (van den Berg, Guy, Lin, Manocha, "Reciprocal n-body collision avoidance", ISRR 2009, published in Springer STAR vol. 70, 2011, pp. 3–19): each agent takes half the responsibility for each pairwise collision, choosing a velocity reduces to "a small linear program", and the method "provides sufficient conditions for collision-free motion". — [UNC GAMMA: ORCA](https://gamma.cs.unc.edu/ORCA/)
- The RVO2 library's public API is float throughout: `RVOSimulator(float timeStep, float neighborDist, size_t maxNeighbors, float timeHorizon, float timeHorizonObst, float radius, float maxSpeed)`. — [RVO2 RVOSimulator.h](https://github.com/snape/RVO2/blob/main/src/RVOSimulator.h)
- DetourCrowd (Recast/Detour) has per-agent update flags `DT_CROWD_ANTICIPATE_TURNS`, `DT_CROWD_OBSTACLE_AVOIDANCE`, `DT_CROWD_SEPARATION`, `DT_CROWD_OPTIMIZE_VIS` and `DT_CROWD_OPTIMIZE_TOPO`, and parameters `collisionQueryRange`, `separationWeight` and `pathOptimizationRange`. Obstacle avoidance is a sampled velocity search with adaptive patterns (`DT_MAX_PATTERN_DIVS = 32`, `DT_MAX_PATTERN_RINGS = 4`) scored by penalties: desired velocity, current velocity, preferred side and collision time. Everything is `float`. — [DetourCrowd.h](https://github.com/recastnavigation/recastnavigation/blob/main/DetourCrowd/Include/DetourCrowd.h); [DetourObstacleAvoidance.h](https://github.com/recastnavigation/recastnavigation/blob/main/DetourCrowd/Include/DetourObstacleAvoidance.h)
- Reynolds' steering behaviours (seek, flee, arrival, obstacle avoidance, separation, path following, leader following) are the classic reactive layer. — [Reynolds, "Steering Behaviors For Autonomous Characters", GDC 1999](https://www.red3d.com/cwr/steer/gdc99/) (cited from prior knowledge; page not fetched in this session)

**Supreme Commander 2 and Factorio**
- *Supreme Commander 1* had per-unit fixed A* paths. On collision, "the existing code would stop the units and wait for the conflict to resolve, rather than rebuilding a new path", because rebuilding on every collision "turns into a compounding problem ... causing the game to grind to a halt". SupCom2 moved to flow fields, and "agents could push each other around as well as slide along walls using physics". — [Emerson, "Crowd Pathfinding and Steering Using Flow Field Tiles", Game AI Pro ch. 23](http://www.gameaipro.com/GameAIPro/GameAIPro_Chapter23_Crowd_Pathfinding_and_Steering_Using_Flow_Field_Tiles.pdf)
- Factorio's pathfinder puts other units into *path cost* instead of hard blocking:
  - `stale_enemy_with_same_destination_collision_penalty = 30` ("units circling a group that has already arrived")
  - `enemy_with_different_destination_collision_penalty = 30`
  - `general_entity_collision_penalty = 10`
  - `ignore_moving_enemy_collision_distance = 5` tiles (moving units further away are ignored)
  - — [Factorio API: PathFinderMapSettings](https://lua-api.factorio.com/latest/concepts/PathFinderMapSettings.html)

**Quake III: blocked handling and link memory**
- Q3 bots handle bumping reactively:
  - The movement layer traces in the move direction and reports obstacles upward, so "When the bot runs into a player it can try to navigate around the player".
  - `BotAIBlocked` falls back to "just some basic dynamic obstacle avoidance code" or `BotRandomMove` ("move in a random direction in the hope to get out").
  - — [van Waveren thesis §14.1](https://fabiensanglard.net/fd_proxy/quake3/The-Quake-III-Arena-Bot.pdf); [ai_dmq3.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/game/ai_dmq3.c)
- Q3's loop breaker, `AVOIDREACH`: every reachability the bot starts using is added to a per-bot avoid list for `AVOIDREACH_TIME = 6` seconds, and once it has been tried more than `AVOIDREACH_TRIES = 4` times inside that window the router skips it ("avoiding reachability %d"). `BotAvoidSpots` also rejects reachabilities that pass through caller-supplied danger spots. — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- StarCraft II's pathing was presented at GDC 2011 ("AI Navigation: It's Not a Solved Problem – Yet", James Anhalt with Alexander Kring and Nathan Sturtevant), covering how SC2 handled large numbers of simultaneous units. Secondary sources say SC2 uses a navmesh with substantial steering on top, and that Anhalt stressed *predictability* of agent behaviour. — [GDC 2011 AI Summit listing (blog)](https://hanecci.hatenadiary.org/entry/20101219/1292762130); [GameDev.net thread](https://www.gamedev.net/topic/624135-does-starcraft2-use-navmesh-a-or-grid-a-for-pathfinding/); [SBGames 2021 paper citing Anhalt](https://www.sbgames.org/proceedings2021/ComputacaoFull/217610.pdf) (all secondary, search excerpts only)

### Inferences
- With ≤16 players and few chokepoints, the contention that matters for a Duke DM bot is **shared single-capacity links**: lifts, narrow doors, ladders/ducts, teleporters (transports) and train doors. A tiny **link reservation table** (link id → owning bot and tick range, integer only) is the CA* idea scaled to a nav graph. Silver himself suggests reserving mesh intersections. A bot that finds a link reserved waits at a holding spot or adds a cost, instead of two bots dancing at a lift door.
- **Deterministic priority rotation.** WHCA*'s "every agent gets highest priority for a short period" can be made lockstep-safe with a pure function, for example `priority = (playerIndex + gameTick / K) mod N`. This removes fixed-order starvation without randomness. Silver's LRA* "agitation noise" escape needs randomness, which must come from the bot's own seed.
- **Q3's AVOIDREACH is directly applicable** as a deterministic loop breaker: count link starts per bot in a tick window and ban a link after N tries. It must use `gameTick`, not wall time. Q3 uses `AAS_Time()` float seconds, which is fine for Q3 because it is not lockstep.
- **Cost-based softness (Factorio) beats hard blocking.** Adding a penalty to links that other bots are on or heading to (and ignoring moving bots beyond a radius) avoids the SupCom1 trap of re-planning on every collision.
- **ORCA and DetourCrowd are a poor fit as-is**: float LP and float sampling. An integer port of ORCA is possible in principle, since the LP is 2D and small, but needs careful fixed-point handling. At 16 agents, simple integer separation steering plus link reservations is likely enough. Note that Duke player-vs-player clipping already prevents overlap physically, so avoidance is only needed to prevent *stalls*, not interpenetration.

### Gaps
- The SC2 GDC 2011 slides were not retrieved, so no primary detail on SC2's steering, determinism or pathfinding budget is available here.
- No source was found on how Q3, UT or Source bots *yield* to a teammate in a doorway beyond random sidestep and link avoidance. No FPS bot reference using reservations was found.
- No published deterministic or fixed-point ORCA implementation was verified.

---

## 4. Deterministic pathfinding in lockstep multiplayer (fixed point, iteration order, node budgets, time slicing, HPA*, desync pitfalls)

### Takeaway
Lockstep games run pathfinding *inside* the synchronized simulation (Supreme Commander: "All units, all AI, and all physics are updating within a SimTick"). Determinism comes from:
- identical math (fixed point, or IEEE floats with the same binary, compiler and instruction set);
- identical work order;
- budgets counted in *nodes or work units* (Factorio: `max_steps_worked_per_tick = 1000` nodes);
- RNG calls whose count is identical on every peer.

The documented desyncs come from uninitialized variables, dangling pointers inside pathfinding components, cosmetic RNG leaking into the sim, stale on-disk caches, and thread-unsafe changes. Hierarchical schemes (HPA*, Factorio's chunk components) and resumable searches (RRA*) are how these games keep path cost bounded per tick.

### Cited Findings

**Pathfinding runs inside the sim**
- Supreme Commander's sim runs at 10 Hz, and "All units, all AI, and all physics are updating within a SimTick function". "In SupCom the entire game state is hashed once per second", and a mismatch ends the game with "Desync Detected". — [Forrest Smith, "Synchronous RTS Engines and a Tale of Desyncs"](https://www.forrestthewoods.com/blog/synchronous_rts_engines_and_a_tale_of_desyncs/)

**Documented desync causes**
- Demigod (same engine): fodder units drifted a few centimetres between machines. The cause was a *dangling pointer to a steering-based pathfinding component*: an ability killed a unit mid-air and deleted the component, the allocator reused the block before the unit landed, and the machines diverged. "One of the most common cases is an uninitialized variable." Desyncs are found by "a binary search of printf-ing the current memory hash as the state is walked". — [Forrest Smith](https://www.forrestthewoods.com/blog/synchronous_rts_engines_and_a_tale_of_desyncs/)
- Age of Empires used command delays like "commands issued during turn 1000 would be scheduled for execution during turn 1002", with turns "typically 200 msec". On sync:
  - They checksummed "the world, the objects, the pathfinding, targeting and every other system", and still "there was always one more thing that slipped just under the radar".
  - Divergence compounds: "a villager would path a tiny bit off, or miss with his spear and take home no meat".
  - "Programmers were not used to having to write code that used the same number of calls to random". Cosmetic randomness had to be isolated by "saving and re-seeding the pseudo-random number generator".
  - Sim code "must not depend on any local factor (such as having free time, special hardware, or different settings)".
  - — [Bettner & Terrano, "1500 Archers on a 28.8", Gamasutra/Game Developer 2001](https://www.gamedeveloper.com/programming/1500-archers-on-a-28-8-network-programming-in-age-of-empires-and-beyond)

**Floating point versus fixed point**
- Floats can be deterministic only under tight conditions. Jon Watte says determinism is achievable "as long as you stick to a single compiler, and a single CPU instruction set". Elijah of Gas Powered Games says "The engine that runs DemiGod, Supreme Commander 1 and 2 rely upon the IEEE754 standard", with FPU precision and rounding asserted every tick. Known breakers: x87 versus SSE and extended precision, FMA (PowerPC), transcendental functions differing between AMD and Intel, debug versus release optimisation, and physics middleware whose iteration counts varied with CPU speed. — [Glenn Fiedler, "Floating Point Determinism"](https://gafferongames.com/post/floating_point_determinism/)
- Secondary and hobbyist lockstep guides converge on fixed point (for example Q16.16, integer-only mul/div/sqrt), a seeded PRNG, per-tick state hashing (for example FNV-1a) and integer-cost A*. Hash-map iteration order and uninitialized memory are named as the usual non-math culprits. — [Game Developer: Minimizing the Pain of Lockstep Multiplayer](https://www.gamedeveloper.com/programming/minimizing-the-pain-of-lockstep-multiplayer); [bugnet.io: How to Debug Desync in Deterministic Lockstep Games](https://bugnet.io/blog/how-to-debug-desync-in-deterministic-lockstep-games) (search excerpts; secondary quality)

**Factorio: work budgets and hierarchical search**
- Factorio's multiplayer uses deterministic lockstep. Developers play with a "Heuristic CRC" (incomplete but fast) checked every tick, and switch to a full-state CRC every tick when hunting a desync. — [Factorio wiki: Desynchronization](https://wiki.factorio.com/Desynchronization); [FFF #55](https://factorio.com/blog/post/fff-55) (search excerpts)
- Factorio budgets pathfinding by **nodes and work, not time**:
  - `max_steps_worked_per_tick = 1000` ("The maximum number of nodes that are expanded per tick")
  - `max_work_done_per_tick = 8000` (per job)
  - `min_steps_to_check_path_find_termination = 2000`
  - `start_to_goal_cost_multiplier_to_terminate_path_find = 2000` (give up when actual steps exceed the initial estimate by that factor)
  - Request admission per tick (`max_clients_to_accept_any_new_request = 10`, short requests up to 100)
  - `short_request_ratio = 0.5` of the per-tick steps goes to short requests
  - `overload_levels {0,100,500}` with `overload_multipliers {2,3,4}`, which raise the per-tick work as the queue grows (the queue length is itself synchronized state)
  - Short and long path caches, plus a negative path cache
  - — [Factorio API: PathFinderMapSettings](https://lua-api.factorio.com/latest/concepts/PathFinderMapSettings.html)
- Factorio's 2019 long-path upgrade (FFF #317):
  - The map is split into 32x32-tile chunks, and each chunk into connected *components* (land and water only, entities ignored). Each component is an abstract node.
  - An abstract search *backward from the goal* (reverse resumable A*) supplies the heuristic for the normal base A*, and the abstract path is "merely" a suggestion.
  - Abstract nodes are kept and the search is resumed when a base node lands in an uncovered chunk.
  - The abstraction is rebuilt only on terrain changes (for example landfill), not on entity changes.
  - A search that may span "many ticks" completes in "only a few ticks".
  - — [Factorio FFF #317](https://www.factorio.com/blog/post/fff-317)

**Supreme Commander 2 flow fields: time slices versus tile caps**
- SupCom2's flow-field rebuilds are queued as dirty items in a priority queue, "where each item in the queue is given a time slice of a fixed number of milliseconds". Separately, "You can enforce low CPU usage by capping the number of tiles or grid squares you commit to per tick." The flow-field cache is keyed by portal-window ID so paths share work, and it supports "prebuild all flow field permutations and store them on disk". — [Emerson, Game AI Pro ch. 23](http://www.gameaipro.com/GameAIPro/GameAIPro_Chapter23_Crowd_Pathfinding_and_Steering_Using_Flow_Field_Tiles.pdf)

**Hierarchical search: HPA* and RRA***
- HPA* (Botea, Müller, Schaeffer, *Journal of Game Development* 1(1), 2004):
  - It abstracts a grid into clusters with entrances. "At the local level, the optimal distances for crossing each cluster are pre-computed and cached. At the global level, clusters are traversed in a single big step."
  - It extends to more than two levels.
  - Reported "up to 10 times faster" than optimised A* with paths "within 1% of optimal".
  - Page numbers differ between listings (1–22 versus 7–28).
  - — [HPA* paper PDF](https://webdocs.cs.ualberta.ca/~mmueller/ps/hpastar.pdf); [UAlberta papersdb](https://papersdb.cs.ualberta.ca/~papersdb/view_publication.php?pub_id=585) (search excerpts)
- Silver's RRA* gives exact abstract distances on demand by *resuming* a backward A*. The paper presents this as a way to spread computation ("If a turn consists of many frames, then the resumable search naturally breaks down further and can be spread across multiple frames"). — [Silver 2005](https://ojs.aaai.org/index.php/AIIDE/article/view/18726)

### Inferences
- **NewDuke3DBot's CLAUDE.md rules match industry practice.** They require integer math, own-seed RNG, synchronized state only, node-count budgets and fixed iteration order. That is the Factorio, StarCraft-style and AoE recipe. Floats would be tolerable only if every peer ran the *same binary on the same instruction set* (Fiedler, GPG). A Windows MSVC build versus a Linux GCC build of NetDuke32 would break that, so integer-only is the correct choice.
- **Budget by node expansions, with a deterministic queue.** Factorio's design is directly reusable: a per-tick global node budget, a per-job cap, admission limits, give-up rules based on actual steps versus estimate, and overload multipliers driven by queue length. Every input to those rules (queue length, job order) must itself be synchronized state, ordered by player index.
- **SupCom2's "fixed number of milliseconds" time slice is the anti-pattern** for anything that feeds the sim. Either SupCom2 used it only for work whose result did not depend on how much was done per slice, or the chapter simplifies. The same chapter's alternative ("capping the number of tiles ... per tick") is the deterministic one. This is flagged as uncertain (see Gaps).
- **Resumable reverse search fits a nav graph well.** A per-goal backward Dijkstra or A* that persists across ticks and is resumed under a node budget (RRA*) is deterministic and amortised. A cost field to a popular goal (for example a weapon spawn) is shared by every bot heading there, like SupCom2's shared flow-field cache keyed by portal.
- **The desync classes to watch in bot code** (all observed in shipped lockstep games):
  - uninitialized fields in bot or path structs;
  - stale pointers or indices into freed sprites (the Demigod bug: a bot holding a sprite index after the sprite is deleted and the slot reused);
  - RNG call count differing between peers (for example a debug-only path that calls `seed_krand`);
  - logic that depends on local timing (AoE "having free time").
- **Desync detection.** Factorio's cheap per-tick "heuristic CRC" plus an expensive full CRC for debugging, and SupCom's once-per-second whole-state hash, are the two models. A cheap hash of each bot's state (position, current link, goal, RNG state) per tick, printed in debug builds on each peer, would localise a bot-caused desync quickly. The bisection method is Forrest Smith's "printf-ing the current memory hash as the state is walked".

### Gaps
- No primary source was found on StarCraft II's deterministic pathfinding internals (fixed point or not, budgets). The search-claimed "StarCraft uses fixed-point integer math" came from an aggregator and is unverified.
- Whether SupCom2's millisecond time slicing affected simulated (synced) results is not explained in the chapter. It could not be resolved.
- Planetary Annihilation: from memory (unverified here), PA used a server-authoritative model with replay ("Chronocam") rather than lockstep, so it is probably not a lockstep example. Not confirmed in this session.
- Factorio FFF #340 "Deep desyncs" and FFF #188 "Bug, Bug, Desync" were not read. They may document specific pathfinding desyncs.

---

## 5. Precomputation: shipping nav data per map (with checksums) versus building at load; verifying identical nav data across peers

### Takeaway
The clearest lockstep precedent is the Spring RTS engine. It precomputes path-estimator data per map and caches it on disk, and stale or corrupt caches caused desyncs. The fix was to make the cache's checksum part of synced state, so a mismatch shows at game start rather than minutes later. Q3, Unreal and Source all *ship* nav data built offline (AAS files, editor-built paths, .nav files), but none of them is lockstep. SupCom2 prebuilt cost fields in the editor and suggests prebuilding flow fields to disk.

### Cited Findings
- Spring RTS:
  - Clients saw warnings like "DESYNC WARNING path-checksum ... does not match local checksum ...; stale PathEstimator-cache?". The engine made "cached path data checksum part of synced state".
  - Fixes included deleting the path cache, *incrementing the path cache version number* (issue 5234), and reverting thread-unsafe changes in `IsBlockedNoSpeedModCheck` (issue 5235).
  - A checksum of 0 can mean a non-writable cache directory, or a spectator using the null pathfinder (issue 6211).
  - — [Spring Mantis #3836](https://springrts.com/mantis/view.php?id=3836); [#5234](https://springrts.com/mantis/view.php?id=5234); [#5235](https://springrts.com/mantis/view.php?id=5235); [#6211](https://springrts.com/mantis/view.php?id=6211); [PathManager.cpp (Debian sources)](https://sources.debian.org/src/spring/104.0%2Bdfsg-3/rts/Sim/Path/Default/PathManager.cpp) (search excerpts; Mantis reports are user-submitted)
- SupCom2: "Cost field data was prebuilt by our editor, which converted walls and geometry slope into cost values". The map editor ran a blur pass near walls, and designers could hand-edit cost. Dynamic changes are applied as "cost stamps" that record the original values, mark sectors dirty and rebuild the portal graph for those sectors and their neighbours. — [Emerson, Game AI Pro ch. 23](http://www.gameaipro.com/GameAIPro/GameAIPro_Chapter23_Crowd_Pathfinding_and_Steering_Using_Flow_Field_Tiles.pdf)
- Q3 compiles AAS offline (bspc), and the reachability code runs in that compiler. Comments show build-version coupling, for example "this only works with bspc 2.1 or higher" in `BotAIPredictObstacles`. — [ai_dmq3.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/game/ai_dmq3.c); [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- Unreal paths are built in the editor ("after a full rebuild of the level ... Show Paths"). Source/L4D nav is built incrementally by the designer, with the elevator moved to each stop. — [Unreal Wiki: Pathing Lifts](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Pathing_Lifts.html); [VDC: L4D Elevators](https://developer.valvesoftware.com/wiki/L4D_Level_Design/Elevators)
- AoE checksummed "the pathfinding" along with the world and objects. — [1500 Archers](https://www.gamedeveloper.com/programming/1500-archers-on-a-28-8-network-programming-in-age-of-empires-and-beyond)
- Factorio rebuilds its chunk-component abstraction only on terrain change, not entity change, which separates static from dynamic nav data. — [FFF #317](https://www.factorio.com/blog/post/fff-317)

### Inferences
- **Building at load on every peer (NewDuke3DBot's current design) avoids Spring's stale-cache class of bug.** There is no cache to go stale. It is only safe if the build is bit-identical on every peer, across compilers, OSes and build types. Spring shows the failure mode when it isn't: a desync appears later and looks unrelated.
- **Hash the built graph and compare it early.** Following Spring, compute a hash (for example FNV-1a over node positions, link types, link costs and mover references, in index order) at the end of `BotNav_BuildForMap`. Print it in the log or console on each peer, and ideally fold it into whatever sync check NetDuke32 already does. A mismatch at map start points straight at the nav build instead of at a mysterious mid-match desync. This also supports the CLAUDE.md requirement to restore temporary world changes (doors, lifts, players) after the build: hashing the relevant sector and sprite state before and after the build would catch a missed restore.
- If an on-disk cache is ever added to speed up loading, version it (Spring #5234) and key it on a hash of the map data *and* the builder version. Even so, it must be hash-checked across peers.
- From memory (feedback note `feedback_bot_priorities.md` in the repo's Claude memory), the user regards map load time as a non-issue and prefers better navigation even at a longer load. That favours heavier build-at-load precomputation (for example exhaustive mover-timing analysis, switch→door resolution, all-pairs or landmark distance tables) over shipped caches.

### Gaps
- No game was found that *exchanges* nav-data hashes between peers before a match starts, beyond Spring's "checksum in synced state". No primary Spring source code was read for exactly when and how the checksum is compared.
- No data was found on how long Spring's or others' precomputation takes, or on the memory and time trade-off for a graph the size of a Duke map.
