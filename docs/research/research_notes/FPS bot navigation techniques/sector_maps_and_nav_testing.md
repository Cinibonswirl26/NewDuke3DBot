# Navigation on sector-based 2.5D maps (Doom, Build) and how navigation quality is measured and tested

Scope: (a) prior art for bots and agents moving through Doom/Build sector maps and the geometry that breaks them; (b) how developers and researchers define, measure and regression-test navigation quality. This is about movement only, not combat. Written for a Duke Nukem 3D deathmatch bot whose current measures are stuck events per bot-minute, stranded time, item reach and rooms visited.

Source notes: wiki.eduke32.com and forums.duke4.net could not be reached from this session (HTTP 503 or the connection was reset), so Duke3D sector-effector behaviour is taken from (1) the 1996 BUILDHLP reference text mirrored on GitHub Pages and (2) the game source itself (the original 1996/2003 GPL code in JFDuke3D, and NetDuke32 in this repo). Claims that come only from search-result snippets of pages that could not be fetched are marked "(snippet only)".

## 1. Build engine specifics that matter for navigation

### Takeaway
A Build map is a graph of sectors joined by "red walls" (walls with `nextsector >= 0`). Whether a player can cross a portal is not a property of the portal itself. It depends on floor and ceiling heights at the crossing point (slopes vary them), on blocking bits on walls and sprites, on sprites the player can stand on (`getzrange` uses a clip *box*), and on the current state of moving sectors. Many important traversals are not geometric adjacency at all: SE7 teleporters, water and sector-over-sector, and ST15/SE17 transport elevators. Several of them work only in particular player states (on the ground, jetpack off, crouch held, waist height).

### Cited findings
**Map structures (Ken Silverman's own documentation, shipped in the EDuke32/NetDuke32 tree)**
- Wall fields: `nextwall` is the "Index to wall on other side of wall (-1 if there is no sector)" and `nextsector` the "Index to sector on other side of wall (-1 if there is no sector)". A red wall is simply one with `nextsector >= 0`. — [Ken Silverman, BUILDINF.TXT, `source/build/doc/buildinf.txt` in this repo](http://www.advsys.net/ken) (header: "Build Engine & Tools Copyright (c) 1993-1997 Ken Silverman")
- Wall `cstat` bits: bit 0 "Blocking wall (use with clipmove, getzrange)"; bit 4 "masking wall"; bit 5 "1-way wall"; bit 6 "Blocking wall (use with hitscan / cliptype 1)". Sprite `cstat` bit 0 is "Blocking sprite (use with clipmove, getzrange)", and bits 4-5 choose FACE, WALL or FLOOR sprite. EDuke32 adds floor/ceiling stat bit 9 "blocking ceiling/floor" and bit 10 "YAX'ed ceiling/floor" (true room-over-room). — `source/build/include/buildtypes.h` in this repo (EDuke32 Build headers; upstream [NetDuke32 repo](https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor))
- `clipmove` keeps an object `walldist` away from walls ("I use 128L as my default. If you increase walldist all of a sudden for a certain object, the object might leak through a wall, so don't do that!"). It returns 0 if it touched nothing, 32768+wallnum for a wall, or 49152+spritenum for a sprite. — buildinf.txt (above)
- `getzrange` "will keep the player from falling off cliffs when you're too close to the edge. This function finds the highest and lowest z coordinates that your clipping BOX can get to. It must search for all sectors (and sprites) that go into your clipping box... better than using sector[cursectnum].ceilingz and .floorz because this searches the whole clipping box... not just 1 point." — buildinf.txt (above)
- `pushmove`: "If after 256 tries, it is unable to push it away, it returns -1, in which case the thing should gib." This is the crush/squish mechanism behind moving sectors. — buildinf.txt (above)

**Sector tags (Duke3D BUILDHLP text, 1996, by Allen H. Blum III and Richard "Levelord" Gray)**
- ST1 (on top of water) and ST2 (underwater) are paired by SE7; "Both sectors must be exactly the same size, or the player is teleported to death." ST15 is the elevator transport, "maximum of 2 floors", with both cars the same size. ST16/ST17 are platforms down/up and ST18/ST19 elevators down/up (each activation reverses direction). ST20/21/22 are ceiling, floor and split doors; ST23 a swing door (SE11); ST25 a slide door (SE15); ST26 a split star-trek door; ST27 a stretching bridge; ST28 a drop floor; ST30 a rotate-rise; ST31 a two-way train; 32767 a secret; 65535 ends the level. — [Duke3D sector tag reference (BUILDHLP copy)](https://ty-matthews.github.io/Duke3D/STREF.HTM)

**Sector effectors (same 1996 reference)**
- SE0/SE1 rotate a sector about a pivot. "If Relative alignment is set on the floor... then all sprites and actors on the floor will rotate with the sector." SE6/SE14 subway cars carry sprites only with relative alignment set, and a locator with hitag 1 makes the subway stop for 5 seconds. — [Duke3D SE reference (BUILDHLP copy)](https://ty-matthews.github.io/Duke3D/SEREF.HTM)
- SE7: a teleporter pairs with the SE7 that has the same hitag. If the sprite is off the floor, "you will only teleport when Duke's waist is at the same height as the sprite". Water pairs must be "exactly the same size or you will teleport to death". — [SEREF](https://ty-matthews.github.io/Duke3D/SEREF.HTM)
- SE17 is a transport elevator between two shafts (both the same size, floors at the correct height difference). SE30 is a two-way train between two locators. SE31/SE32 move a floor/ceiling to the SE's height. SE24 is a conveyor (needs relative alignment). SE25 a piston. SE10 auto-closes doors (hitag 128 = 4 s). SE22 (teeth door) "was not tested in the game, so use it at your own risk". — [SEREF](https://ty-matthews.github.io/Duke3D/SEREF.HTM)

**Exact SE7 and water behaviour, from the game source (NetDuke32 `actors.cpp`, SE7 handler and `P_Submerge`/`P_Emerge`)**
- A floor teleporter fires only if the player is `on_ground`, the sector lotag is 0, the SE sits on the floor, `jetpack_on == 0`, `transporter_hold == 0` and `jumping_counter == 0`. On firing it sets `transporter_hold = 13` at both ends of a two-way pair. It also telefrags any other player standing within `PLAYER_WALLDIST<<1` of the destination. — `source/netduke32/src/actors.cpp` (SE7 handler, about lines 4150-4215), [upstream NetDuke32](https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor)
- Sector-over-sector SE7 (sprite not on the floor) moves the player when `|SE z - player z| < 6144`. With the jetpack on, this happens only while jump or crouch is held. — same file
- Diving (ST1 to ST2) requires `on_ground`, `z >= floorz`, and either crouch held or `vel.z > 2048`. Surfacing happens when `z < ceilingz + 1080` and `vel.z <= 0`. — `actors.cpp` `P_Submerge`/`P_Emerge`
- A Duke4.net reply says underwater SE7s "were really only designed for entering and exiting water, not teleporting to different underwater areas" (snippet only). — [Duke4.net: Connecting submergible water sectors](https://forums.duke4.net/topic/6242-connecting-submergible-water-sectors)

**Measured player limits (this repo's design doc, for comparison with the heuristics below)**
- Step-up < 20<<8 standing; max jumpable ledge ~83<<8; headroom 44<<8 standing and 22<<8 crouched; clip radius ~164. Listed geometry gotchas: slopes, SE7 sector-over-sector, TROR (SE40/41/`yax_*`), floor-sprite bridges, blocking wall sprites, masked blocking walls. — `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`

### Inferences
- Because `getzrange` scans a clip box rather than a point, a position whose own sector floor is a pit can still be supported by a neighbouring ledge or sprite. Node sampling that reads sector floor heights at a point will therefore disagree with real movement at ledge edges. Sampling with `getzrange`/`clipmove` (as this bot does) is the right ground truth.
- SE7 and water traversals depend on input state: be on the ground, jetpack off, crouch to dive, hold jump or crouch while flying. They should be modelled as typed links with preconditions and an action, not as adjacency. The 13-tick `transporter_hold` and telefrag radius matter for link cost and for safety at arrival points.
- Moving sectors (SE0/6/14/30, ST16-19) can carry the player only when the floor has relative alignment set. That is per-map data, readable at build time, which decides whether "standing on it" is a valid traversal or a fall/crush risk.

### Gaps
- Could not read the EDuke32 wiki (SE40/SE41 TROR, `spritebridge`, ST29 teeth doors, 16384 lock bit). The behaviours above come from the 1996 reference and the source. EDuke32-only effectors were not checked against the wiki.
- No documentation found on how Build handles non-convex sectors or sectors with several wall loops in path-related terms; Ken's buildinf.txt has no section on it.

## 2. Existing bots for Build-engine and Doom-engine games, and how they fail

### Takeaway
Published prior art is thin. The stock 1996 "dukebot" (still in JFDuke3D, EDuke32-derived ports and NetDuke32) plans with a breadth-first search over the sector/red-wall graph, using crude height filters measured only at portal midpoints, and recovers from collisions by "wiggling". Doom's Cajun/ZCajun bots have no global planner: they use straight-line "Reachable" traces and monster-style chase directions. The only serious planner for sector maps found is AutoDoom (Eternity Engine). It rebuilds a radius-inflated copy of the map with glBSP, plans over convex subsectors, and simulates what switches do to sector heights. Raw-pixel RL agents in ViZDoom still fail basic navigation. No bots were found for Blood, Shadow Warrior or Ion Fury.

### Cited findings
**Original dukebot (`computergetinput`, 1996, GPL 2003)**
- `computergetinput()` runs a BFS from the bot's sector to the target player's sector through every wall with `nextsector >= 0`. It skips a neighbour if, at the *wall midpoint*, the gap between its ceiling and floor is less than `28<<8` (unless the neighbour is an ST15-22 elevator or door sector), or if its floor is more than `72<<8` above the current one. It also expands through SE7 sprites to their partner's sector. — [JFDuke3D `src/player.c`, computergetinput()](https://github.com/jonof/jfduke3d/blob/master/src/player.c)
- Steering: the bot aims for the first sector on the BFS path. It picks the red wall into it whose endpoints straddle the line to that sector's vertex centroid, otherwise the longest such wall, and heads for the wall midpoint pushed slightly inward, with goal z = `floorz - (32<<8)`. If there is no path, it looks for a visible item sprite in 4 random sectors. — [same file](https://github.com/jonof/jfduke3d/blob/master/src/player.c)
- Stuck handling: each tick it test-runs `clipmove` with its velocity (radius 164). When blocked it counts consecutive blocked ticks. It jumps on the 4th tick if the wall's far floor is within `24<<8`, crouches if the ceiling is low, and adds a pseudo-random strafe "wiggle" made from sine sums of `totalclock`. After more than 32 blocked ticks it drops its goal and searches again. It uses C `rand()` and `totalclock`, which are not lockstep-safe. — [same file](https://github.com/jonof/jfduke3d/blob/master/src/player.c)
- The NetDuke32 refactor (`DukeBot_GetNextWallForPath`) adds checks for `CSTAT_WALL_BLOCK`, slopes, underwater (ST2) and jetpack fuel (>= 106), and the 16384 "locked" bit. The maintainer's comment: "I think this needs better documentation. Still having a hard time figuring out everything this does." — `source/netduke32/src/dukebot.cpp` at commit b0d6482 (the first commit, upstream code) in this repo; [upstream](https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor)
- Dukebots were "originally intended only for playtesting" and started with `/a /q#`. Newer editions have a DM-Bots menu. — [Duke Nukem Wiki: Dukebot](https://dukenukem.fandom.com/wiki/Dukebot) (snippet only)
- Duke4.net posters: "the vanilla monster seeking routine is trash, but it's good enough given the level design of the base game"; "the wigglin is not enough to avoid getting stuck on walls in any complex environment". A bot author ("DukeThought") notes that Duke 3D levels have many features that confound bots. — [Duke4.net: how did enemies navigate maps?](https://forums.duke4.net/topic/11710-source-code-stuff-how-did-enemies-navigate-maps); [Duke4.net: DukeThought](https://forums.duke4.net/topic/9586-dukethought/) (both snippet only)

**Doom: Cajun/ZCajun (ZDoom/GZDoom)**
- `DBot::Reachable` traces a straight line from bot to target. It fails on any one-sided or blocking line. At each two-sided line it requires the far floor to be `<= last_z + MAXMOVEHEIGHT` and the headroom `>= player height`, or a closed door with a special (`ceiling == floor && line->special`), and the sector must not be "dangerous" (nukage/lava). — [GZDoom `src/playsim/bots/b_func.cpp`](https://github.com/ZDoom/gzdoom/blob/master/src/playsim/bots/b_func.cpp) (© 1999 Martin Colberg)
- Movement uses monster-style `Roam`/`NewChaseDir`/`TryWalk`. `CleanAhead` refuses to stand over drop-offs higher than `MaxDropOffHeight`, and `Move` checks keys for locked doors. — [GZDoom `b_move.cpp`](https://github.com/ZDoom/gzdoom/blob/master/src/playsim/bots/b_move.cpp)
- Doom's own monsters use the sector graph only to spread sound. `P_RecursiveSound` floods across two-sided lines, skips them when `openrange <= 0` ("closed door"), and stops at a second `ML_SOUNDBLOCK` line. — [id Software DOOM `linuxdoom-1.10/p_enemy.c`](https://github.com/id-Software/DOOM/blob/master/linuxdoom-1.10/p_enemy.c)
- Skulltag/Zandronum use their own bot code instead of ZCajun, configured by BOTINFO bot scripts. A tracker entry reports a lift desync tied to the bots' design (snippet only). — [Zandronum wiki BOTINFO](https://wiki.zandronum.com/BOTINFO); [Zandronum tracker](https://zandronum.com/tracker/view.php?id=317)
- Sources conflict on mod bots and doors: one ZDoom forum reply says TDBots "can't open doors thanks to engine limitations", another post says TDBots open doors, hit switches, use lifts and get teleported (snippets only). — [TDBots thread](https://forum.zdoom.org/viewtopic.php?p=1151989); [ZDoom forum](https://forum.zdoom.org/viewtopic.php?p=1102206)
- ZDoom modders building nav data proposed placing points at BSP subsector centres and line-testing to touching subsectors. They warned that BSP subsector quality makes routes odd (snippet only). — [ZDoom forum: exporting subsector data](https://forum.zdoom.org/viewtopic.php?p=1215099)

**AutoDoom (Ioan Chera, 2013, Eternity Engine): the closest prior art**
- The `BotMap` is "an equivalent map of the real map in which an actor with 0 width can fit in the same space as one with width on the real map" (configuration space), built "thanks to TempBotMap and glBSP". It plans over subsectors connected by `Neigh` records, which "can also represent vertices, when two subsectors are only connected through corners". "MetaSectors" (simple, thing, line, compound) handle 3D floors and solid things. — [AutoDoom `source/autodoom/b_botmap.h`](https://github.com/ioan-chera/AutoDoom/blob/AutoDoom/source/autodoom/b_botmap.h), [`b_msector.h`](https://github.com/ioan-chera/AutoDoom/blob/AutoDoom/source/autodoom/b_msector.h)
- The pathfinder uses "Dijkstra graph search, needed because of varying subsector sizes". A commented hack penalises edge subsectors "because the bot tends to easily fall off ledges because it chooses the subsector closest to the edge. FIXME: Still needs improvement." — [AutoDoom `b_path.cpp`](https://github.com/ioan-chera/AutoDoom/blob/AutoDoom/source/autodoom/b_path.cpp)
- `b_lineeffect.cpp` keeps "stacks of modified sector floorheights and ceilingheights", pushing the effect of each line special to reason about access ("Especially relevant for Doom lifts, which need both states for walking past areas"). It treats crushers as hazards except when they are needed "to regain access". — [AutoDoom `b_lineeffect.cpp`](https://github.com/ioan-chera/AutoDoom/blob/AutoDoom/source/autodoom/b_lineeffect.cpp)

**Other engines' lessons on movers**
- Unreal: "simple obstacles like doors, lifts and ladders pose problems for bots and require special nodes". Lifts use `LiftCenter`/`LiftExit`, and bots misread `BumpOpenTimed` movers as doors. — [Unreal Wiki: Pathing Lifts](https://unrealarchive.org/wikis/unreal-wiki/Legacy:Pathing_Lifts.html) (snippet only)
- Valve Source: `nav_trouble_report orphan` flags nav areas not connected to the rest of the mesh. Quick-saving a generated mesh skips analysis and leaves data "missing ... required by the CS Bots". A Steam user reports bots teleporting over nav gaps (user comment). — [Valve: Advanced Nav Editing](https://developer.valvesoftware.com/wiki/L4D_Level_Design/Advanced_Nav_Editing); [Valve: Nav Mesh Editing](https://developer.valvesoftware.com/wiki/Nav_Mesh_Editing); [Steam thread](https://steamcommunity.com/app/550/discussions/3/598517032946829432)

**ViZDoom research agents**
- ViZDoom (Kempka et al., CIG 2016, best paper) tested agents on a basic move-and-shoot task and a maze-navigation task. — [arXiv 1605.02097](https://arxiv.org/abs/1605.02097v2)
- The Visual Doom AI Competitions required bots to "understand their surroundings, navigate, explore, and handle the opponents at the same time". The conclusion: RL bots "are not yet able to successfully compete against humans". — [Wydmuch, Kempka, Jaśkowski 2018, arXiv 1809.03470](https://arxiv.org/pdf/1809.03470)
- CIG 2018 track 1 was re-evaluated after a grading bug: one bot "wasn't able to leave the starting room", which caused timeouts on several maps. — [ViZDoom group: CIG 2018 re-evaluation](https://groups.google.com/g/vizdoom/c/UQXrW6rJupM) (snippet only)
- Lample and Chaplot split deathmatch play into a navigation phase (explore, collect items, find enemies) and an action phase. — [arXiv 1609.05521](https://arxiv.org/pdf/1609.05521v1)

### Inferences
- The stock dukebot's failure modes follow from its design:
  - It checks heights only at portal midpoints. A sloped, partly blocked or sprite-cluttered portal can pass the filter and still be impassable where the bot crosses.
  - It filters with 72<<8 for climbs (the measured jump limit is ~83<<8, but walking up needs < 20<<8) and 28<<8 for headroom (between crouch 22<<8 and stand 44<<8). So it routes into ledges it can only cross by jumping, and into vents it can only cross crouched. Only a "jump after 4 blocked ticks" reflex covers this.
  - It aims at the longest red wall, steers straight at it inside a sector that may be non-convex, and has no idea of door, lift or switch state beyond the lotag ranges. The wiggle-and-repath loop is the only recovery.
- AutoDoom's two key ideas map directly onto Duke3D:
  - Plan in configuration space (walls inflated by the player radius, convex cells) rather than over raw sectors.
  - Simulate what activators (switches, lifts) do to sector heights, so the reachable set can be reasoned about per state.
- The ledge-falling FIXME in AutoDoom is the same class of problem as a "ledge guard". Planners that prefer the closest cell edge produce falls; a cost on cells near drops is the common fix.
- No source gives a stuck rate or coverage figure for any Doom or Build bot. There is no external benchmark number to compare against.

### Gaps
- Not verified: whether xDuke, hDuke and EDuke32 mainline still ship the original `computergetinput` unchanged (JFDuke3D and NetDuke32 do).
- No bots found for Blood (NBlood/BloodGDX/Raze), Shadow Warrior (VoidSW/JFSW) or Ion Fury. Odamex and Doom 64 bots were not found either.
- The Doom Wiki "Bot" page returned 403. Zandronum's bot navigation internals (bot scripts, any path nodes) are not documented in sources I could reach.
- No measured results (stuck rate, coverage) were found for AutoDoom.

## 3. Sector/portal graphs as an alternative or complement to sampled nodes

### Takeaway
The sector graph is exact, cheap and always available as *topology*: which sectors touch, through which wall, and which SE/ST tags act on them. It is not a *traversability* model. Every approach that works on sector maps adds geometry on top: AutoDoom (inflated geometry plus convex BSP cells), navmeshes in AAA engines, and nodes sampled with a physics simulator. The robust pattern is hierarchical. Use sectors and portals for coarse routing, dynamic-state reasoning (doors, lifts, switches, keys) and as the unit for coverage metrics. Use sampled, simulator-checked links for local movement, and check where the two disagree.

### Cited findings
- The original dukebot shows the pure sector-graph approach. Passability is checked at one point per portal, and steering goes straight at a portal midpoint. — [JFDuke3D `player.c`](https://github.com/jonof/jfduke3d/blob/master/src/player.c)
- Doom's `P_RecursiveSound` uses the sector graph with a dynamic "is the opening closed?" test (`openrange <= 0`). This is a cheap state-aware flood, but for sound, not movement. — [DOOM `p_enemy.c`](https://github.com/id-Software/DOOM/blob/master/linuxdoom-1.10/p_enemy.c)
- AutoDoom does not plan over sectors. It plans over convex subsectors of a radius-inflated rebuild of the map, and uses metasectors to keep the link to the real sector and its heights. — [AutoDoom `b_botmap.h`](https://github.com/ioan-chera/AutoDoom/blob/AutoDoom/source/autodoom/b_botmap.h)
- In general a navmesh is not complete ground truth: "the nav-mesh may not cover the entire map and there are often gaps between patches of the nav-mesh that cannot be traversed by just walking". — [Lu, Georgescu, Verwey 2022, arXiv 2209.00570](https://arxiv.org/abs/2209.00570)
- "Navigation meshes... are not designed to resemble the freedom of movement that a human player experiences. Any agent exclusively following these trajectories will fail to explore the environment to the same degree a human would and it is therefore likely to miss navigation-related bugs." — [Bergdahl et al., EA SEED, CoG 2020, arXiv 2103.15819](https://arxiv.org/abs/2103.15819)
- Ubisoft La Forge: "complex abilities like double-jumps make NavMeshes intractable in many practical scenarios", which motivated learned navigation. — [Alonso et al. 2020, arXiv 2011.04764](https://arxiv.org/abs/2011.04764); [La Forge blog](https://www.ubisoft.com/en-us/studio/laforge/news/6bRtGllmfhuDqTHRS6KVLj/deep-reinforcement-learning-for-navigation-in-aaa-video-games)
- This project's design doc rejected Recast (floating point is a lockstep risk, and it handles SE7/TROR, moving sectors and sprite bridges badly) and also rejected keeping the sector BFS ("can't deliver human-like movement or fine platforming"). — `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`

### Inferences
- Reasons a pure sector/portal graph is unreliable in Build:
  - Sectors can be large, non-convex and sloped, so "in the same sector" does not mean "can walk straight there".
  - A red wall can be partly blocked by masked or blocking walls (cstat bit 0) or blocking sprites, and can be one-way in practice (drop-downs).
  - Heights at a portal change along its length (slopes) and over time (doors, lifts, ST16-19, SE31/32).
  - Sprites (floor-sprite bridges, crates) create walkable surfaces that are not in the sector graph.
  - SE7 sector-over-sector and TROR mean two sectors can overlap in xy.
- Good uses of the sector graph alongside sampled nodes:
  - A hierarchical first pass: sector-level A* with per-portal costs taken from the node graph, which bounds node-level A*.
  - The state layer: which activator changes which sector's heights (as AutoDoom's line-effect stacks do).
  - Diagnostics: two sectors that share a red wall but have no node link across it are a ready list of "border pairs" to explain or fix, which matches this repo's `bot_split_report`/`borders.py` approach.
  - Coverage units: "rooms" = sectors or sector clusters.
- A cross-check with no false positives: for every sector pair that the sector-portal BFS (with generous height filters plus SE7/ST15 links) says is connected but the node graph does not, either the node sampler missed something or the geometry really blocks it. Either way it is worth listing.

### Gaps
- No published comparison was found that measures sector-graph planning against navmesh or sampled-node planning on Doom or Build maps.
- Not researched here: Quake III AAS (convex areas plus typed "reachabilities"), the closest classic hybrid; another research thread covers it.

## 4. How navigation quality is measured and tested (industry and research)

### Takeaway
Industry and research use a small set of measures:
1. **Success rate on point-to-point goals**, judged against ground truth about whether a valid path exists.
2. **Path efficiency** (SPL).
3. **Coverage of an expected-reachable set**: % of navmesh goals reached, and unique positions at a fixed resolution.
4. **Where agents time out or get stuck**, as spatial clusters.
5. **Unexpected reachability**: positions reached that lie outside the expected set.

"Near-perfect" in research means about 99%+ success with path efficiency close to optimal on held-out start/goal pairs (DD-PPO reports 99.9% success). Industry runs bot tests nightly and sorts failures by cause. RL methodology recommends ~10+ seeds, robust aggregates (IQM) and bootstrap confidence intervals.

### Cited findings
**Reachability and coverage testing**
- Lu, Georgescu, Verwey (Microsoft Research/Oxford, arXiv 2022): "A large proportion of bugs that occur in game worlds are related to reachability". Testers must check that every area that should be reachable is, and that forbidden areas are not. — [arXiv 2209.00570](https://arxiv.org/pdf/2209.00570)
- Method details from the same paper:
  - Goals are sampled from the navmesh as the expected set.
  - A position counts as new if it is more than 1 m from every earlier one (K = 1).
  - Reached goals are coloured green and unreached goals red. Non-goal points found within 3 m of the navmesh are magenta, and points further away are yellow, marking "unexpected" reachability, often a bug.
  - 16 parallel agents per map, 4 seeds.
  - 200K steps on the small map (about 30 min) and 10M steps on the large maps (10 h on one machine, covering a 1.5 km x 1.5 km map).
  - Go-Explore found both seeded bugs (reaching the top of a wall and falling off the map; entering a solid block).
  - Goal-based resets covered the navmesh fastest but found far fewer unique positions than visitation-count resets.
  - Go-Explore needed ~50x the timesteps for ~200x the area, and the authors propose it for "nightly continuous testing suites". — [arXiv 2209.00570](https://arxiv.org/pdf/2209.00570)
- Bergdahl et al. (SEED, EA), "Augmenting Automated Game Testing with Deep RL" (CoG 2020):
  - A "Stuck Player" sandbox records the positions where agents time out, "clearly indicating where on the map the agents get stuck".
  - "Using a navigation mesh is not an effective way of finding areas where players could get stuck. These areas are often found in places human players are not expected to reach and are therefore very rarely covered by the navigation mesh."
  - A scripted navmesh agent missed a wall with no collision; the RL agent found it.
  - They use "frames required to reach a certain percentage of max reward" as a difficulty measure (80% of max: 88.2M frames on Exploit-Explore, 298.8M on Navigation, 342.0M on Dynamic Navigation). — [arXiv 2103.15819](https://arxiv.org/pdf/2103.15819)
- EA SEED's curiosity-driven agents "learn the complex navigation mechanics required to reach the different areas around the map" to improve playtesting coverage (Gordillo et al., CoG 2021). — [EA SEED](https://www.ea.com/seed/news/cog2021-curiosity-driven-rl-agents); [arXiv 2103.13798](https://arxiv.org/abs/2103.13798)
- EA SEED (CoG 2023):
  - Quadratic Bezier path following "significantly reduced the number of times that vehicles got stuck" and gave a "39% decrease in the mean total time it took for a vehicle to navigate its path" (Battlefield 2042).
  - CCPT explores "in the proximity of a demonstrated path".
  - "Scripted bots... still do a lot of work in AAA game testing", but "each time a feature change breaks an existing test, a new one must be built." — [EA SEED: ML research for AAA game testing](https://www.ea.com/seed/news/seed-ml-research-aaa-game-testing); [Gillberg et al. 2023, arXiv 2307.11105](https://arxiv.org/abs/2307.11105)
- DICE "AutoPlayers" (GDC 2019, Jonas Gillberg) run from full 64-player soak tests down to scripted test cases. Battlefield V needed testing of 601 features, "around 0.5M hours" if done manually. — [GDC Vault: AI for Testing, Battlefield V](https://gdcvault.com/play/1025905/AI-for-Testing-The-Development); [EA SEED](https://www.ea.com/seed/news/seed-ml-research-aaa-game-testing)
- Massive (The Division, Philip Dunstan, interviewed by Tommy Thompson, March 2020):
  - Knowing at once when the navmesh breaks was an early priority.
  - Client bots follow a "golden path" and flag areas they "get stuck in and cannot return from".
  - Failures are sorted into three causes (mission content, game systems, the bot itself), and the target is zero in each.
  - Tests run nightly. Humans still check that "you can't walk off" or reach areas through navmesh gaps. — [Game Developer: The Secret AI Testers inside The Division](https://www.gamedeveloper.com/design/the-secret-ai-testers-inside-tom-clancy-s-the-division)
- Static connectivity checks: Valve's `nav_trouble_report orphan` lists nav areas not connected to the rest of the mesh. — [Valve Developer Wiki](https://developer.valvesoftware.com/wiki/L4D_Level_Design/Advanced_Nav_Editing)

**Point-to-point success and efficiency**
- Anderson et al. 2018 define SPL (Success weighted by inverse Path Length): per episode, success × shortest / max(actual, shortest), averaged. It is 0 for failures and 1 for an optimal success. They recommend reporting distance-to-goal at the end and collision counts alongside it. — [arXiv 1807.06757](https://arxiv.org/pdf/1807.06757)
- Critiques: SPL ignores turning time and depends on path-length distribution (ObjectNav Revisited); SCT (success weighted by completion time) addresses the dynamics. — [Batra et al. arXiv 2006.13171](https://arxiv.org/pdf/2006.13171); [Yokoyama et al. arXiv 2103.08022](https://arxiv.org/pdf/2103.08022)
- "Near-perfect" in practice: DD-PPO agents reach the goal 99.9% of the time after 2.5 billion frames (Habitat PointGoal). The paper title calls these "Near-Perfect PointGoal Navigators". — [Meta AI blog](https://ai.meta.com/blog/near-perfect-point-goal-navigation-from-25-billion-frames-of-experience/); [arXiv 1911.00357](https://arxiv.org/abs/1911.00357v2)
- Ubisoft La Forge's RL navigation reached at least 90% point-to-point success in every scenario, 100% on one map and 93% in a realistic environment. They note the remaining failures may have had no valid path. — [Ubisoft La Forge blog](https://www.ubisoft.com/en-us/studio/laforge/news/6bRtGllmfhuDqTHRS6KVLj/deep-reinforcement-learning-for-navigation-in-aaa-video-games); [arXiv 2011.04764](https://arxiv.org/abs/2011.04764)

**Statistics with noisy seeds**
- Colas, Sigaud, Oudeyer 2018: every deep RL paper Henderson et al. reviewed used 5 seeds or fewer. They give a power analysis for choosing seed counts with the t-test and the bootstrap CI test. — [arXiv 1806.08295](https://arxiv.org/abs/1806.08295v2)
- Agarwal et al. 2021 recommend the interquartile mean (IQM) and stratified bootstrap CIs. With 3 runs the bootstrap CIs underestimate the true 95% CI, and percentile CIs work reasonably from about N = 10 runs for median and IQM. The `rliable` library implements this. — [arXiv 2108.13264](https://arxiv.org/pdf/2108.13264)

### Inferences (mapping to the Duke3D bot's current measures)
- **Stuck events per bot-minute** match EA's timeout positions and Massive's "stuck and cannot return" flags. Industry practice adds two steps:
  - Cluster stuck events by place (sector or link) and report the clusters, not just the rate.
  - Sort each cluster by cause: bot fault (planner or follower), map impossibility (graph says yes, physics says no), or dynamic (a door, lift or other player).
  - A rate can fall while one bad spot remains, so "zero clusters above N seconds per map" is a stricter target than a lower mean.
- **Item reach** maps to point-to-point success rate. A cleaner and less chaotic test is a fixed battery of scripted trials: from every spawn to every item (or a fixed random sample), using `bot_goto`-style goals, with no opponents. Record success (within a tick budget) and SPL-like efficiency (actual ticks / planned shortest ticks). Ground truth "should be reachable" comes from the static graph plus simulator-proven links, which is the analogue of the navmesh goal set in Lu et al. Trials are independent of match chaos, so before/after comparisons become close to exact under determinism.
- **Rooms visited** maps to coverage. Define the expected set as sectors reachable in the static analysis and report the % reached. Also log "unexpected" positions: sectors or positions the bot occupied that the graph says are unreachable or not in the main component. These are Lu et al.'s yellow points, and they reveal graph gaps (missing links) rather than bot failures.
- **Stranded time** corresponds to trap regions. The same static analysis that defines expected reachability should list trap components, so stranded time can be split into "entered a known trap" (planner bug) and "ended up in an unknown region" (graph gap).
- **A possible operational definition of "near-perfect navigation"** for this bot, in the same style as the research thresholds, with numbers to be chosen by the team:
  - Point-to-point success ≥ 99% on all reachable pairs of all 41 maps.
  - Mean efficiency ≥ ~0.9 of the planned optimum.
  - Zero persistent stuck clusters and zero stranded seconds outside designed traps.
  - Coverage of every statically reachable sector in long matches.
  - All reported with IQM and bootstrap CIs over ≥ 10 seeds when match-based metrics are used.
- Industry also runs a cheap static gate before any bot run: a connectivity/orphan report (Valve) or navmesh-break detection (Massive). This repo's split census (`splits.py`, `bot_split_report`) is the equivalent and can serve as an exact nightly regression check, with bot runs as the slower noisy layer.

### Gaps
- GDC talk content (Battlefield V AutoPlayers; Rare's Sea of Thieves automated testing) is behind GDC Vault and was not reviewed. No public figures were found for navigation-specific stuck rates in shipped titles.
- Not read in full: Gordillo et al. 2021's exact coverage metric (grid or voxel definition).
- Not found: Ubisoft La Forge or King material on navmesh regression testing across builds beyond the RL navigation paper. Microsoft Project Malmo was not investigated.
- No source defines a standard "stuck event" (for example a minimum duration or displacement threshold). Definitions are product-specific: EA uses episode timeouts, Massive "cannot return from".
