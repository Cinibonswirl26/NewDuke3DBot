# Movement execution, stuck recovery and learned navigation for game bots

Scope: how bots reliably *execute* hard navigation links (jumps, ledges, water, flying) and
recover when stuck, across physics-prediction, planning and learned (RL) approaches, judged
against our constraints: an exact, integer, side-effect-free replica of Duke3D player physics
(`BotSim_Step`), lockstep determinism, and a budget of about 100-300 µs per bot per 30 Hz tick.

Context from this repo, used for the inferences below (not external sources):
- `BotSim_FromPlayer` / `BotSim_Step` are called only from `bot_nav.cpp` (map-load proofs) and
  `bot_debug.cpp`. Nothing in `bot_path.cpp` or `dukebot.cpp` calls the simulator at run time, so
  link execution today is open-loop steering checked by stuck timers, not prediction.
  (grep of `source/netduke32/src`, this session.)
- One `BotSim_Step` is `getzrange` + `pushmove` + vertical physics + `clipmove` + `pushmove`
  (`bot_sim.cpp` lines 15-16, 88, 119, 350, 368). Its cost per step has not been measured.
- The design doc's stuck mix: moving-no-progress 20%, doors 11%, strafe drift 10%, pushing a wall
  7%, jump and swim links 7% each; about 3.3-3.4 stuck events per bot-minute
  (`docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`, lines 350, 449, 537).
- From memory (note `feedback_bot_priorities.md`): the user grades the bot mainly on exploration
  and pathfinding. Stuck events count most because they are "visible dumb bot moments". They
  accept longer map loads if navigation improves.

---

## 1. Physics-prediction-based execution (Quake III prediction; TAS tools; input-sequence search with an exact simulator)

### Takeaway
Quake III is the closest shipped precedent. Its bot carries a copy of the player movement code
(`AAS_PredictClientMovement`). It uses that copy twice: at build time to prove reachabilities,
and at run time to check a jump or step before committing to it. Mid-air it re-solves a simple
trajectory to steer toward the landing spot. TAS tools (HLStrafe/Bunnymod XT, TMInterface,
DSDA-Doom build mode, custom game re-implementations) take this further. They search over
input sequences with an exact simulator using save/restore of state. Exhaustive search blows up
fast, so in practice they use short horizons, small input alphabets, and local mutation of a
known-good sequence.

### Cited findings

**Quake III `AAS_ClientMovementPrediction` / `AAS_PredictClientMovement` (be_aas_move.c)**
- Signature: start origin, presence type, on-ground flag, velocity, `cmdmove` (command movement
  vector), `cmdframes` (how many frames the command applies), `maxframes`, `frametime`, a
  `stopevent` bitmask, and a `stopareanum` (stop on entering that AAS area). It returns end
  position, velocity, frames used and the stop event. The header comment says "assumes regular
  bounding box sizes", "out of water jumping is not included" and "grappling hook is not
  included". The code is float (`float phys_friction, phys_gravity ...`). Default frametime is
  0.1 s. — [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)
- Stop events used in the code: `SE_HITGROUND`, `SE_HITGROUNDDAMAGE`, `SE_HITGROUNDAREA`,
  `SE_ENTERWATER`, `SE_ENTERSLIME`, `SE_ENTERLAVA`, `SE_GAP`, `SE_LEAVEGROUND`. A sibling entry
  point, `AAS_ClientMovementHitBBox`, stops when the predicted player touches a given box (used
  in reachability building). — [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c), [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- **Run-up computation.** `AAS_JumpReachRunStart` finds where a bot should start its run for a
  jump reachability. It predicts 2 frames of full-speed movement (cmdmove 400) *backwards* from
  the jump start, stopping on water/slime/lava/damage/gap. If that hits a hazard, it falls back
  to the jump start itself. — [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)
- **Closed-form jump solve.** `AAS_HorizontalVelocityForJump(zvel, start, end, &speed)` computes
  the horizontal speed needed to land on `end` from the jump apex height and fall time. It fails
  if the target is above the apex or needs more than `phys_maxvelocity`. — [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)
- **Build-time proofs.** Reachability generation calls `AAS_PredictClientMovement` /
  `AAS_ClientMovementHitBBox` for jumps, walk-off-ledges, and rocket and BFG jumps
  (`AAS_RocketJumpZVelocity`, `AAS_BFGJumpZVelocity`). The search is over a candidate start
  point plus a solved velocity, not over arbitrary input sequences. — [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)
- **Runtime predict-before-commit.** `BotWalkInDirection` (called by `BotMoveInDirection`), when
  asked to jump, sets `cmdmove[2]=400`, `cmdframes=1` and `maxframes = PREDICTIONTIME_JUMP/0.1`
  (PREDICTIONTIME_JUMP = 3 s, so 30 frames). It predicts until ground, damage or liquid. It
  refuses the move if:
  - the prediction did not finish (`move.frames >= maxframes`);
  - it would land in slime or lava or take fall damage;
  - the landing point is next to a gap (`BotGapDistance`), along either the landing velocity or
    the intended direction.

  For plain walking it predicts only 2 frames, to catch hazards. — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- **Jump execution.** `BotTravel_Jump` first runs to the predicted run-start point at a speed
  proportional to distance (capped). Near the jump start it calls `EA_Jump` if the start is
  closer than 24 units, `EA_DelayedJump` if closer than 32, and moves toward the reach end at
  600. `BotFinishTravel_Jump` then moves straight at the reach end at "max speed when traveling
  through the air" (800). It stops pushing if it has overshot backwards within 24 units.
  — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- **Mid-air correction.** `BotAirControl` integrates the current velocity under gravity in small
  steps (up to 50 iterations) until the predicted height drops below the goal height. It then
  steers horizontally toward the goal from that predicted crossing point, with speed scaled by
  the remaining miss distance (capped at 32 units). — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- **Water exit is heuristic and random.** `BotTravel_WaterJump` swims at the reach end with
  `dir[2] += 15 + crandom()*40` and presses move-up within 40 units. That uses non-seeded
  randomness, so it is not lockstep-safe. Prediction explicitly excludes out-of-water jumps.
  — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c), [be_aas_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_move.c)

**TAS tools: exact simulators plus input search**
- HLStrafe is "a library for Half-Life player movement prediction and optimization". Its
  features: "Full ground and air player movement prediction", and "Optimal movement computation"
  (maximum acceleration, fastest turning, maximum deceleration, speed-preserving). It also does
  "Vectorial strafing: look into an arbitrary direction while strafing" and automatic jumping and
  duck-tapping. Bunnymod XT uses it as the back end for TAS support and the TAS editor.
  — [HLTAS/hlstrafe](https://github.com/HLTAS/hlstrafe)
- bxt-rs (Half-Life) lists a brute-force optimizer among its TAS features. Its TAS editor re-runs
  the TAS in a second game instance in the background and shows the real path as you edit.
  — [YaLTeR/bxt-rs README](https://github.com/YaLTeR/bxt-rs/blob/4a00b772eb9d08874775ade287baf3e9ae7670a2/README.md)
  (via search summary; README not read in full)
- TMInterface (Trackmania) bruteforce is a local search. It starts from a base run, randomly
  mutates inputs inside an "input change timeframe", scores each attempt at an "evaluation
  timeframe", and keeps only improvements. The author estimates 524,292 possible states per tick.
  Even at an assumed 1,000 attempts per second, exhausting 4 ticks would take about 9.353 billion
  years. — [TMInterface bf intuition](https://sai-moen.github.io/TMInterface-AS-SaiMoen/blog/bf_intuition)
- DSDA-Doom build mode (Doom; integer fixed-point engine) has `brute_force.start depth
  [forward_range strafe_range turn_range] conditions`, which automatically tries command
  sequences until a condition holds (common use: glides). Depth is capped at 35 tics. A "no
  monsters" variant runs faster but may desync.
  — [dsda-doom build_mode.md (mirror)](https://github.xiaohuzi123231346.workers.dev/T-117/dsda-doom/blob/master/docs/guides/build_mode.md); canonical repo [kraflab/dsda-doom](https://github.com/kraflab/dsda-doom)
- A user report puts an 8-frame brute force with small input ranges at about 58 billion
  combinations, taking almost 4 days split over 32 parallel runs.
  — [Doomworld thread on TASing with dsda-doom](https://test.doomworld.com/forum/topic/136480-questions-about-tasing-with-dsda-doom)
  (via search summary; exact post not verified)
- The NES Arkanoid TAS author disassembled the game and re-implemented only the
  gameplay-relevant routines in C++ (no graphics or sound) to brute-force it. It used about a
  year of compute on 6 cores. TASVideos forum posts describe savestate-and-rollback bots and
  stress cutting the input alphabet and depth. — [TASVideos 6347S](https://tasvideos.org/6347S), [TASVideos forum: brute-force bot](https://tasvideos.org/Forum/Topics/5544)

### Inferences
- **Our replica is stronger than Q3's.** Q3's predictor is a float approximation ("assumes
  regular bounding box sizes", no water jump). Ours is claimed exact and integer, built from the
  engine's own `clipmove`/`getzrange`/`pushmove`. Q3 only uses prediction to veto unsafe moves.
  With an exact simulator we can also choose and replay inputs, the way TAS tools do, and the
  result is deterministic by construction.
- **Biggest cheap gain: predict before committing (the Q3 pattern, made exact).** Before
  take-off on JUMP / GAP_JUMP / DROP / DIVE / SURFACE / jetpack links, call
  `BotSim_FromPlayer(self)` and roll out the planned input until landing or 30-45 ticks. Accept
  only if the landing sector/node is the link's target (and no damage or death). Otherwise keep
  running up, re-align, or back off. This is integer, uses only synchronized state, and costs
  one rollout per take-off attempt, not per tick.
- **Replay the proof.** The map-load proof already found an input sequence that works from a
  specific start state (position, velocity, angle, on-ground). Store the sequence per link: per
  tick `fvel`, `svel`, bits, and the start-state tolerance window. At run time the follower's job
  splits in two:
  1. Reach a start state inside the window (a "funnel", see section 2).
  2. Play the script.

  Before playing, re-simulate the script from the bot's actual state (one rollout). If it still
  lands on target, commit. If not, run a small search (see below). This is the TAS
  "known-good base run plus local mutation" idea.
- **A small runtime search is affordable only at decision points.** Search K candidate
  primitives (e.g. jump now / in 1 / 2 / 3 ticks × 3 strafe offsets) over a horizon of H ticks.
  That is K·H `BotSim_Step` calls. Example: 12 × 30 = 360 steps. Whether that fits depends on
  the unmeasured `BotSim_Step` cost. At an assumed 1-3 µs per step (estimate; must be measured),
  it is 0.4-1 ms: too much every tick, fine once per link entry, or spread over 2-4 ticks with a
  node-expansion-style step budget. That matches the CLAUDE.md rule of budgeting by counts, not
  wall-clock.
- **Water.** Q3's water exit is a random heuristic and its predictor ignores it. Our sim
  includes water physics (swim up on jump, down on crouch, per the design doc), so DIVE/SURFACE
  and SWIM links can get the same predict-and-commit treatment Q3 lacked. That bears directly on
  the "swim link" 7% of stuck events.

### Gaps
- No measured cost per `BotSim_Step` in this repo. The design doc records think-time maxima
  (about 168-280 µs) but not simulator throughput. Measure it before sizing any runtime search.
- I did not find documentation of how the Bunnymod XT / bxt-rs optimizer mutates inputs, or a
  "path to input sequence" planner paper for FPS movement. TAS tools optimize speed along a
  human-chosen route rather than certify bot links.
- No Duke3D/Build-engine TAS tool was found. DSDA-Doom is the closest (integer engine,
  tic-based brute force).

---

## 2. Planning for agents with momentum (MPC, kinodynamic search, motion primitives, recorded inputs, Mario A*)

### Takeaway
In games, the proven pattern is: simulate (or record) trajectories offline to build a
link/edge graph, then at run time follow edges with either replayed inputs or a short-horizon
forward search with the real simulator. Baumgarten's 2009 Mario agent ran A* over copies of the
world state each frame and cleared every level. Sampling MPC (Hämäläinen 2014) works for
physically simulated characters, but in float physics and at far higher cost than our budget.
For Duke3D, "motion primitives plus exact rollout" fits better than general RRT/MPC.

### Cited findings
- **Mario AI 2009.** Robin Baumgarten's A* controller won the 2009 Mario AI Competition (15
  submissions) and cleared all levels. The organizers describe it as searching through state
  space with A*. Figures show its simulated future paths. — [Togelius, Karakovskiy, Baumgarten, "The 2009 Mario AI Competition" (CEC 2010)](https://gpbib.cs.ucl.ac.uk/gp-html/Togelius_2010_cec.html); [Venus Patrol coverage](https://venuspatrol.com/2009/09/a-better-mario-built-robin-bau)
- In the agent's source, "The SearchNode class contains a node, including its action, and a copy
  of the world state". `LevelScene.java` "contains most of the world-state, and holds the Mario
  object and enemy objects", and `AStarSimulator.java` holds the search. So the agent clones the
  game state and steps it forward per candidate action. — [jumoel/mario-astar-robinbaumgarten](https://github.com/jumoel/mario-astar-robinbaumgarten)
  (README only; I could not fetch the source files, so action set, heuristic and per-frame time
  budget are unverified)
- **Platformer jump graphs.**
  - Pre-simulating jumps from every ledge cell into a connectivity graph ("CheckJump") costs
    36-146 ms, after which queries are plain A* on a sparse graph. An A* over augmented states
    (movement phase, jump origin, initial velocity) is described as much more memory- and
    time-hungry, acceptable offline or for single NPCs.
    — [SBGames paper (sol.sbc.org.br)](https://sol.sbc.org.br/index.php/sbgames/article/download/45433/45194/) (via search summary)
  - Surfacer (Godot) pre-parses levels into a platform graph whose edges are movement
    trajectories (jump, fall, walk), searched with A* at run time. — [SnoringCatGames/surfacer](https://github.com/SnoringCatGames/surfacer)
  - **Recorded input edges.** A GameDev.net tutorial records "the inputs you use from the point
    you jump/fall off of a platform, until the time you stand on the next one" and replays them
    as graph edges. — [Generalized Platformer AI Pathfinding (GameDev.net)](https://gamedev.net/tutorials/programming/artificial-intelligence/generalized-platformer-ai-pathfinding-r3924)
  - Bishop and Churchill (FDG 2022) note that pathfinders tend to produce "super-human paths
    that would be impossible to implement by humans" and change A* action evaluation to keep
    paths human-feasible. — [fdg22pathfinding.pdf](https://www.cs.mun.ca/~dchurchill/publications/pdf/fdg22pathfinding.pdf)
- **Engine navmesh link generation is trajectory-checked, then traversed by animation.** Unity
  walks NavMesh edges, checks whether the jump landing is on the NavMesh and the trajectory is
  unobstructed, then creates an Off-Mesh Link. Unreal runs automatic link generation for each
  navmesh border edge. — [Unity manual](https://docs.unity3d.com/2020.3/Documentation/Manual/nav-BuildingOffMeshLinksAutomatically.html); [Unreal docs](https://dev.epicgames.com/documentation/unreal-engine/automatic-navigation-link-generation)
- La Forge notes that in the NavMesh baseline, "possible jump trajectories are simulated and
  links are added". Hand-adding links for one small toy map "took us a few hours".
  — [Alonso et al., arXiv:2011.04764](https://arxiv.org/abs/2011.04764)
- **Sampling MPC for simulated characters.** Hämäläinen et al. (SIGGRAPH 2014) plan control
  trajectories "a few seconds ahead" online with Sequential Monte Carlo for a 36-DOF character
  (balancing, recovering from disturbances). A follow-up, C-PBP, is a general-purpose MPC
  method. — [Online Motion Synthesis Using SMC](https://mediatech.aalto.fi/publications/graphics/OnlineSMC)
- **Reactive path following (Valve).** Left 4 Dead moves every actor toward a "look ahead" point
  farther down the path, with local obstacle avoidance ("(Re)pathing is cheap"). Climbing is
  "algorithmic, using a similar technique to local obstacle avoidance": traces find the ledge
  height and forward edge. — [Booth, "The AI Systems of Left 4 Dead" (2009)](https://cdn.fastly.steamstatic.com/apps/valve/2009/ai_systems_of_l4d_mike_booth.pdf)
- NextBot's `PathFollower` types path segments `DROP_DOWN`, `CLIMB_UP`, `JUMP_OVER_GAP` and
  ladders, with segment-specific "reached" tests in `IsAtGoal`. For example, a drop-down counts
  as done by the landing segment, and a climb-up once the feet are above the goal plus step
  height. It skips avoidance within 50 units of a `CLIMB_UP` goal and forces a standing posture
  before climbs and gap jumps. — [NextBotPathFollow.cpp](https://github.com/ValveSoftware/source-sdk-2013/blob/master/src/game/server/NextBot/Path/NextBotPathFollow.cpp)

### Inferences
- **The best fit is motion primitives with an exact rollout (a "funnel").** Treat each typed
  link as having an entry funnel: a set of start states from which a known primitive (recorded
  or solved inputs) is proven by rollout to reach the target. At load, the prover can sample
  several start states around the link start (different speeds, approach angles, ±N units) and
  record which primitive works from each. That gives a small lookup table: "from speed bucket
  S and angle bucket A, use script P". At run time the follower drives into a covered bucket,
  then plays the script. This is the platformer "recorded input edges" idea, made robust to
  approach variation and deterministic.
- **Strafe drift (10% of stuck events) points to a momentum-aware controller.** HLStrafe derives
  optimal inputs analytically from the movement equations ("maximum deceleration", "fastest
  turning"). The Duke analogue is to invert one tick of `BotSim` friction and acceleration:
  pick the `fvel`/`svel` whose predicted next velocity best matches the desired velocity
  toward the lookahead point. That one-step MPC costs one `BotSim_Step` per candidate (or zero
  if the acceleration equations are inverted in closed form, in integers). It cancels lateral
  momentum instead of steering by heading alone.
- **Full kinodynamic planners are not needed.** RRT, state lattices and SMC/MPC over long
  horizons are built for continuous float dynamics and unknown structure. The graph already
  encodes structure, and links are short. So the useful horizon is one link (≤ ~45 ticks), and
  a discrete primitive set is enough. RRT and SMC also need randomness. If ever used, they must
  draw only from `seed_krand(&bot->rand)` and stop at a fixed sample count, never a time limit.
- **Baumgarten's agent re-plans every frame from the true state.** That is what makes an
  imperfect plan robust. The cheap version for us is re-simulating the current script from the
  real state each tick while a link is executing (H ≤ remaining ticks, one rollout). When the
  prediction stops landing on target, switch to a search or abort.

### Gaps
- I found no published use of MPC or kinodynamic planning in a shipped FPS bot. The FPS
  evidence is Q3 (predict and veto) and Valve (reactive following, algorithmic climbing). The
  MPC evidence comes from physics-character animation and platformers.
- The Baumgarten agent's per-frame compute budget and its handling of simulator mismatch could
  not be verified (source files not fetched).

---

## 3. Learned navigation (Ubisoft La Forge, EA SEED, ML-Agents, FTW, ViZDoom, hide-and-seek, Go-Explore) and lockstep viability

### Takeaway
Deep RL can learn complex 3D traversal (jumps, double jumps, jump pads) at ≥90% success. That
is worse than the near-100% our analytic graph-plus-simulator approach targets. It needs 10^8
environment steps, and the networks are orders of magnitude over a 100-300 µs CPU budget. Float
inference is also not bit-reproducible across machines, so it would desync a lockstep netgame
unless it is re-engineered as small integer-only fixed-point inference. RL's proven industrial
role is offline: test agents that find stuck spots and exploits. Go-Explore's "archive states,
return by restoring the simulator, explore from there" fits our deterministic, savestate-able
setup well as an offline tool.

### Cited findings
- **Ubisoft La Forge (Alonso, Peter, Goumard, Romoff; NeurIPS 2020 workshop).**
  - Observation: a local 3D occupancy map ("BoxCasts", which "can be generated and cached
    offline"), a 2D depth map from RayCasts, velocity, relative and absolute goal position, and
    the previous action.
  - Actions: continuous jump, forward, strafe and rotate; jump is binarized in the environment.
  - Training: Soft Actor-Critic with an LSTM. Hyperparameters: 2 hidden layers of 1,024 neurons,
    one LSTM layer of 1,024, replay buffer 4,000,000.
  - Results: "at least 90% success rate on all tested scenarios". Target success was 100% on the
    Toy Map and 90% on the Big Map (300 m × 300 m × 100 m). Without local perception the agent
    "plateaus at about 80%" after 100M steps.
  - Deployment: the authors say "solutions need to run on a tight budget at runtime" and that
    they use "internal tools for Neural Network inference in game engines". No inference timing
    is given.

  — [arXiv:2011.04764](https://arxiv.org/abs/2011.04764) (PDF text read)
- **EA SEED (Bergdahl, Gordillo, Tollmar, Gisslén; CoG 2020).**
  - Observation: position relative to goal, velocity, rotation, goal distance, is-climbing,
    ground contact, jump cooldown, reset timer, and "12 ray casts".
  - Training: PPO, on one training server plus 4 client machines (Threadripper 1950X, GTX 1080
    Ti), at about 10,000 interactions per second (30,000 actions per second with action repeat
    3).
  - Frames to reach 80% of max reward: 88.2 M (Exploit), 298.8 M (Navigation), 342.0 M (Dynamic
    Navigation).
  - On stuck spots: "using a navigation mesh is not an effective way of finding areas where
    players could get stuck … rarely covered by the navigation mesh". The "Stuck Player" sandbox
    maps where agents time out.
  - Conclusion: RL "is better suited for modular integration where it can complement rather than
    replace existing techniques".

  — [arXiv:2103.15819](https://arxiv.org/abs/2103.15819) (PDF text read)
- SEED's companion work uses curiosity-driven agents to maximize playtesting coverage in
  navigation environments with jumps, climbable objects and elevators.
  — [Gordillo et al., arXiv:2103.13798](https://arxiv.org/abs/2103.13798) (via search summary)
- **Go-Explore (Ecoffet et al., Nature 2021).**
  - Loop: select an archived state, return to it, explore from it, update the archive. The paper
    names "detachment" (forgetting how to reach states) and "derailment" (not returning before
    exploring).
  - The easiest return is when the world is "deterministic and resettable": restore the
    simulator state. Brittle trajectories are then made robust in a "robustification" phase.
  - Restoring state rather than replaying trajectories solved Montezuma's Revenge level 1 "45
    times faster".

  — [arXiv:2004.12919](https://arxiv.org/abs/2004.12919); [arXiv:1901.10995](https://arxiv.org/abs/1901.10995); [Uber blog](https://www.uber.com/us/en/blog/go-explore/)
- **Float inference is not reproducible.** Cross-platform inconsistency in deep learning is
  largely due to floating-point summation order, which can change with thread scheduling.
  Integer computation avoids it. — [RepDL, arXiv:2510.09180](https://arxiv.org/html/2510.09180v1).
  A NeurIPS 2023 study found inference results can differ across platforms and even on the same
  platform. — [NeurIPS 2023 paper](https://papers.neurips.cc/paper_files/paper/2023/file/af076c3bdbf935b81d808e37c5ede463-Paper-Conference.pdf) (via search summary).
  Integer-quantized learned codecs achieve cross-platform-identical decoding at a small accuracy
  cost (about 0.3% BD-rate). — [arXiv:2212.01330](https://arxiv.org/abs/2212.01330) (via search summary)
- **Lockstep basics.** Every client runs the same simulation and only inputs are exchanged.
  — [Deterministic Lockstep in Networked Games (HdM Stuttgart)](https://hdms.bsz-bw.de/files/7107/DeterministicLockstepInNetworkedGamesPaper.pdf)
- **Other systems named in the brief.** These were not re-read this session; listed for
  completeness:
  - DeepMind's Quake III CTF "FTW" agents learned from pixels with population-based training.
    — [Jaderberg et al., arXiv:1807.01281](https://arxiv.org/abs/1807.01281)
  - ViZDoom is a Doom-based visual RL research platform.
    — [Kempka et al., arXiv:1605.02097](https://arxiv.org/abs/1605.02097)
  - OpenAI hide-and-seek agents learned locomotion and tool use in a physics simulator.
    — [Baker et al., arXiv:1909.07528](https://arxiv.org/abs/1909.07528)
  - Unity ML-Agents is a general platform for training agents in Unity.
    — [Juliani et al., arXiv:1809.02627](https://arxiv.org/abs/1809.02627)

### Inferences
- **Runtime RL controller: not viable as specified.** A La Forge-sized policy (2×1024 MLP plus a
  1,024-unit LSTM plus 3D/2D conv encoders) is very roughly 10^7 multiply-adds per step (my
  estimate from the layer sizes). On one CPU core that is milliseconds, more than 10× over
  budget. It is also float and would desync lockstep.
- **A tiny integer-only policy would fit** (e.g. a 32-64-unit MLP in int8/int32 fixed point, a
  few thousand multiply-adds, deterministic if every op is integer and the order is fixed). But
  RL's measured ceiling (~90%) is below what exact rollout already offers for links.
- **Where RL could fit: as a learned tie-breaker or residual on top of the simulator check.**
  Every action it proposes is verified by `BotSim` rollout before being used, so it can never
  make execution worse than the analytic path. Training cost is SEED-scale (10^8 frames). Even
  at a guessed few thousand ticks per second in `bot_turbo` headless runs, that is days of CPU
  per map family. Low priority.
- **Highest-value "learned" idea: Go-Explore-style offline stuck hunting.** Our engine is
  deterministic and the sim state is a small struct, so return-by-restore is free. Plan:
  1. Archive cells: nav nodes × coarse velocity.
  2. From archived states, run random or seeded input bursts in BotSim (or the real engine in
     turbo).
  3. Record states from which no nav node is reachable again: traps, the "Stuck Player"
     analogue.
  4. Record states where the bot leaves the graph's coverage without a matching link.

  This finds both stuck spots and missing links, the same use SEED reports, with no learning.
- **Determinism rule for anything learned or random:** draw only from `seed_krand(&bot->rand)`;
  read only synchronized state; use integer weights shipped identically to every peer (content
  checksum); no float. Q3's `crandom()` in water jumps and TFBot's `RandomInt` are examples of
  what must not be copied as-is.

### Gaps
- No public inference timings for La Forge's or SEED's deployed policies.
- I found no game shipping a neural movement policy inside a lockstep simulation, and no study
  of integer-only RL policies for game navigation. The integer-inference evidence comes from
  compression and LLM reproducibility work.
- FTW, ViZDoom, hide-and-seek and ML-Agents were not examined for movement-execution specifics
  this session. They are general RL platforms or results, with no published CPU-per-tick figures
  relevant here.

---

## 4. Stuck detection and recovery in shipped bots (NextBot, TF2 bot, Q3, UT2004/Pogamut, L4D)

### Takeaway
Shipped bots detect stuck in roughly three ways:
- **Displacement over a speed-scaled time window** (NextBot: 100 units).
- **A per-link deadline by travel type** (Q3: 5-10 s, cut short when blocked).
- **Several detectors in parallel** (Pogamut: no movement for 3 s, small position-history
  diameter, approach/retreat oscillation).

Their recoveries are crude: jump plus a random strafe (TF2), sidestep and flip side (Q3), random
direction (Q3 in solid), re-pick goal (Q3, after 0.4 s blocked), temporarily avoid a link that
was chosen too often (Q3: 6 s window, more than 4 tries), remove edges (Pogamut). None diagnose
*why* they are stuck. With an exact simulator we can diagnose: compare predicted against actual
motion.

### Cited findings
- **NextBot `ILocomotion::StuckMonitor` (Source SDK 2013).**
  - `STUCK_RADIUS` is 100 units. If the bot has not requested movement for 0.25 s it resets the
    anchor and cannot be "stuck".
  - Otherwise, if it stays within 100 units of the anchor for longer than
    `escapeTime = STUCK_RADIUS / (0.1*desiredSpeed + 0.1)`, it is stuck and `OnStuck()` fires.
    The deadline scales with intended speed: about 3.3 s at 300 u/s, computed.
  - While stuck, `OnStuck` is re-sent every 1.0 s. Moving more than 100 units from the anchor
    clears the state ("UN-STUCK").
  - Exemptions for "off the ground" and "on a ladder" are present but commented out.

  — [NextBotLocomotionInterface.cpp](https://github.com/ValveSoftware/source-sdk-2013/blob/master/src/game/server/NextBot/NextBotLocomotionInterface.cpp)
- **NextBot `PathFollower`.**
  - **Fell-off-path detection.** If the current goal is higher than the max jump height above
    the feet (not on a ladder, not mid-climb, not on stairs), and the bot is stuck or within 25
    units horizontally, it checks the *next* segment. If that is also unreachable it raises
    `OnMoveToFailure(FAIL_FELL_OFF)`, invalidates the path and calls `ClearStuckStatus("Fell off
    path")`. The comment says this avoids getting "stuck in a loop here and not move".
  - **Obstacle avoidance** (`Avoid`) runs on a 0.5 s timer ("low frequency check until we
    actually hit something"). It is skipped while jumping, climbing or airborne, uses feelers of
    hull width/4 ("keep this small to avoid lockups when groups of bots get close"), and
    `FindBlocker` waits for blocking actors.

  — [NextBotPathFollow.cpp](https://github.com/ValveSoftware/source-sdk-2013/blob/master/src/game/server/NextBot/Path/NextBotPathFollow.cpp)
- **TF2 bot `CTFBotMainAction::OnStuck`.**
  - It logs position, path goal and stuck duration, then calls `Jump()` and presses left or
    right strafe with 50/50 `RandomInt`.
  - A commented-out block would warp the bot to its next path goal after more than 3 s stuck
    ("do something drastic").
  - Another commented-out block would, if the bot touched a `func_door`/`prop_door` in the last
    2 s, block the nav areas under the door ("assume the door is locked").
  - In Mann vs Machine, a bot stuck on a teleporter or dispenser destroys it.

  — [tf_bot_behavior.cpp](https://github.com/ValveSoftware/source-sdk-2013/blob/master/src/game/server/tf/bot/behavior/tf_bot_behavior.cpp)
- **Quake III link deadlines.**
  - `BotReachabilityTime` gives each chosen reachability a deadline: 5 s for walk, crouch,
    barrier jump, walk-off-ledge, jump, swim, water jump and teleport; 6 s for ladder, rocket
    jump and BFG jump; 8 s for grapple; 10 s for elevator, jump pad and func_bob.
  - The current reachability is dropped and re-chosen when the deadline passes, the goal area
    changes, or the bot's area changes.
  - Being blocked accelerates the deadline: `if (result->blocked) ms->reachability_time -= 10 *
    ms->thinktime;`.

  — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- **Quake III avoid-reach (temporary link blacklist).** Every chosen reachability goes into a
  per-bot list for `AVOIDREACH_TIME` (6 s). Re-choosing it within the window increments a try
  counter. When tries exceed `AVOIDREACH_TRIES` (4), `BotGetReachabilityToGoal` skips that link.
  Separately, for an unchanged goal it refuses a reachability that leads back to the area it
  just came from. — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
- **Quake III blocked detection and handling.**
  - `BotCheckBlocked` traces the bot's box 3 units ahead, with the bottom raised by step height
    and the top lowered 10 units. It flags "blocked" only for non-world entities (players,
    movers), not walls. When in an area without reachabilities, it also flags
    `MOVERESULT_ONTOPOFOBSTACLE`.
    — [be_ai_move.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_ai_move.c)
  - `BotAIBlocked`:
    - in a solid area, `BotRandomMove` (random yaw, move at 400);
    - if blocked by a BSP mover, look up the button or trigger that opens it
      (`BotGetActivateGoal`) and go activate or shoot it;
    - otherwise sidestep perpendicular, and on failure flip `BFL_AVOIDRIGHT` and move
      diagonally back and to the other side;
    - if still blocked after 0.4 s, reset the item/long-term goal timers to force a new goal.

    The header calls it "very basic", and says that before reaching this code "the bot should
    predict which doors to open, which buttons to activate". — [ai_dmq3.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/game/ai_dmq3.c)
- **UT2004 / Pogamut.** Navigation "uses 3 stuck detectors":
  - `AccUT2004TimeStuckDetector(bot, 3000)`: does not move for 3 s (small velocity delta);
  - `AccUT2004PositionStuckDetector`: position-history diameter below a minimum, with
    `DEFAULT_HISTORY_LENGTH`, `DEFAULT_MIN_DIAMETER`, `DEFAULT_MIN_Z`;
  - `AccUT2004DistanceStuckDetector`: counts getting closer against getting farther from the
    target, and "if it oscillates more than two times -> STUCK".

  The stuck state reports which detector fired and which `NavPointNeighbourLink` the bot failed
  to traverse. The slides say detectors' reliability "differs" by map, usually due to a "poor
  navigation graph", and remind that the "world is non-deterministic, be sure to check how the
  action is executing". The graph can be edited (`navBuilder.removeEdge`) and the all-pairs path
  matrix recomputed (`fwMap.refreshPathMatrix`, O(n³)).
  — [Pogamut lecture 5 slides (2016)](https://diana.ms.mff.cuni.cz/pogamut_files/lectures/2015-2016/Pogamut_3-2016-Lecture-05-Slides-Navigation.pdf) (PDF text read)
- The Pogamut tutorials' typical response is to mark the target nav point as taboo for a period
  and return the bot to a nearby nav point.
  — [Pogamut 3.3.0 tutorial](https://diana.ms.mff.cuni.cz/maven-sites/pogamut/3.3.0/pogamut-ut2004/tutorials/ch05s04.html) (via search summary); class `UT2004GetBackToNavGraph` exists — [coverage report](https://diana.ms.mff.cuni.cz/maven-sites/pogamut/3.5.2-SNAPSHOT/pogamut-ut2004/cobertura/cz.cuni.amis.pogamut.ut2004.agent.navigation.UT2004GetBackToNavGraph.html)

### Inferences
- **Our "moving-no-progress" category (20%) is what Pogamut's oscillation detector and Q3's
  per-link deadline target.** Measure progress as *graph cost-to-go to the current link's
  target* (or distance along the path), not raw displacement, which is what NextBot uses. Then
  "moving but not progressing" is caught early: cost-to-go not improving for N ticks, or more
  than two approach/retreat reversals. The deadline should scale with the link's proven
  traversal time from the BotSim proof (e.g. 2× proof ticks plus slack). Q3's flat 5 s is too
  long for a 0.5 s jump and too short for a lift.
- **Simulator-based diagnosis: the distinctive opportunity.** On a stuck event (or every few
  ticks while executing a link), snapshot the bot (`BotSim_FromPlayer`) and simulate the inputs
  it actually issued over the last K ticks from the state K ticks ago (keep a ring buffer of
  synced states and inputs).
  - **Sim matches reality and both fail** → planning/link error: the link or the follower's
    inputs are wrong. Penalize or fix the link; Q3 avoid-reach style.
  - **Sim succeeds but reality didn't** → a dynamic cause the sim does not model: a player,
    sprite, door or moving sector in the way, or sector state differing from load time. Wait,
    sidestep, Use the door, or repath around the dynamic blocker. Do not penalize the static
    link.

  The ring buffer holds synced state only, so it is deterministic. This classifies the
  door/player/wall categories automatically and avoids poisoning good links with failures caused
  by other players.
- **Replace random nudges with a searched escape.** On stuck, try K escape primitives (back off
  8/16 ticks, strafe left/right, jump forward, crouch forward, turn ±45° and walk) in BotSim for
  H ticks. Pick the one that reaches a nav node or most reduces cost-to-go, with ties broken by
  `seed_krand`. Same cost model as section 1; it runs only on stuck events (~3 per bot-minute),
  so the cost is negligible.
- **Recovery ladder (each step deterministic and tick-counted):**
  1. Predicted-progress check: early detection, cost-to-go based.
  2. Diagnosis by replay: static or dynamic cause.
  3. For a dynamic cause: wait or yield (NextBot `FindBlocker` / wait timer), Use for doors,
     sidestep.
  4. Searched escape primitive.
  5. Repath with a link penalty (already implemented: 4 s per failure).
  6. Temporary per-link block after N failures in a window (Q3: more than 4 tries in 6 s), plus
     NextBot-style "fell off path" detection. If the bot is below the path with no route back,
     invalidate the plan immediately instead of waiting for the stuck timer.
  7. Log for offline repair.
- **Already done here (per design doc):** synced per-link failure counts that add 4 s of cost per
  stuck event and decay on success; fixed credit assignment to the link that actually succeeded.
  That is Q3 avoid-reach, made global and deterministic. What is missing compared with the
  shipped bots is the *early* (cost-to-go) detection, the per-link-type deadline, and
  "fell off path" invalidation, if not already present.
- **Lockstep flags.** Q3 (`AAS_Time`, `FloatTime`, `random()`, `crandom()`), NextBot
  (`gpGlobals->curtime` timers) and TFBot (`RandomInt`) all use wall-clock-like timers and
  global RNGs. Port them as `gameTick` counts and `seed_krand(&bot->rand)`. Pogamut's 3,000 ms
  becomes 90 ticks.

### Gaps
- I could not access the Counter-Strike bot (Booth, GDC 2004) talk; the GDC Vault page is login
  gated. I found no CS bot stuck-handling source in the Source SDK 2013 tree.
- No published success numbers for any of these recovery strategies. Q3, Valve and Pogamut
  give mechanisms, not measured stuck rates.
- No Game AI Pro chapter dedicated to stuck detection or recovery was found. One volume 3
  chapter, "But, It Worked on My Machine!", may be relevant but was not read.

---

## 5. Automated navigation validation: executing every link with a bot

### Takeaway
I found no published system that certifies *every* navigation link by executing it with a bot.
The documented practice is:
- trajectory checks at link build time (Unity, Unreal, Q3, and our BotSim proofs);
- RL or curiosity-driven agents that explore and record where they time out (EA SEED);
- autonomous level exploration agents for annotation (Darken).

The missing tier is cheap for us to build, because the game runs headless in turbo, is
deterministic, and lets us place a bot in any start state. Execute each link with the real
follower in the real engine from several start states, record success, and feed a per-link
reliability table back into costs.

### Cited findings
- SEED's "Stuck Player" sandbox has "five areas where the agent will get stuck when entering".
  The analysis plots "positions of the agents at" time-out. Navmesh agents cannot find such
  areas because they are "rarely covered by the navigation mesh". RL agents also found a
  missing-collision wall shortcut that the scripted NavMesh agent never used.
  — [arXiv:2103.15819](https://arxiv.org/abs/2103.15819); [SEED CoG 2020 slides](https://media.contentapi.ea.com/content/dam/ea/seed/presentations/seed-cog2020-augmenting-automated-game-testing.pdf)
- Unity creates off-mesh links only if the landing is on the NavMesh and the trajectory is
  unobstructed. Unity's issue tracker reports auto links generated "unevenly" or starting and
  ending in "semi-random places" on terrain. — [Unity manual](https://docs.unity3d.com/2020.3/Documentation/Manual/nav-BuildingOffMeshLinksAutomatically.html); [Unity issue tracker](https://issuetracker.unity3d.com/issues/auto-off-mesh-links-are-not-generated-correctly-on-terrains)
- Darken et al. use an autonomous agent to annotate and test levels ("Level Annotation and Test
  by Autonomous Exploration"). — [NPS paper](https://faculty.nps.edu/cjdarken/pubs/levelexploration-3page.pdf) (title only, not read)
- Go-Explore's deterministic "return by restoring state, then explore" makes exhaustive
  reachability probing cheap. — [arXiv:1901.10995](https://arxiv.org/abs/1901.10995)
- Q3's reachability builder certifies jump links by prediction, not execution: one solved
  velocity plus `AAS_PredictClientMovement`. — [be_aas_reach.c](https://github.com/id-Software/Quake-III-Arena/blob/master/code/botlib/be_aas_reach.c)

### Inferences
- **Link exerciser harness** (offline, `bot_turbo`, monsters off as in the user's settings). For
  each link L and each of M start states (proof start, ±speed, ±angle, arriving from each
  in-link's direction):
  1. Place a bot (or spawn it at the in-link's node and `bot_goto`).
  2. Command a path that must use L.
  3. Run the real follower until it reaches L's target or hits a tick deadline (2× proof time).
  4. Record success, failure tick, final position and stuck classification.

  The result is a per-link success rate. Since the runs are deterministic, rerunning the same
  build gives the same table, so before/after comparisons are exact per link. That avoids the
  ±6 secrets / ±1.3 rooms match chaos noted in CLAUDE.md.
- **Use the table three ways:**
  1. Regression metric: count of links below 100% success.
  2. Cost feedback: computed at map load from the same deterministic harness on every peer, or
     shipped as an identical data file.
  3. Bug finder: links where the BotSim proof says yes and the real engine says no point to a
     sim/engine mismatch, like the design doc's "red-wall steps the sweep and the real player
     disagree on".
- **Lockstep flag for offline repair data.** Cost tables learned from a user's local matches and
  saved per machine would differ between peers and desync the netgame. Learned or repaired nav
  data must be:
  - recomputed identically at load on every peer (like the graph build);
  - or shipped as a versioned file whose checksum is compared at netgame start;
  - or limited to in-match synced state (what the current per-link failure counts already do).
- **A Go-Explore-style trap finder complements the exerciser.** The exerciser finds links that
  exist but fail. Random-burst exploration from archived (node, velocity) states finds places
  the bot can *end up* that have no way back: traps, ledges onto sprite tops, water exits. That
  addresses the split-region and stranded-bot problems in the design doc.

### Gaps
- No primary source describes Ubisoft's or EA's production navigation validation pipelines
  beyond the research papers above. Whether they execute every navmesh link automatically is
  unknown.
- No per-link certification success rates are published anywhere I found, so there is no
  external benchmark for "near-perfect".
