# Bot field notes

Facts about the Build engine, Duke Nukem 3D's maps and the bot's own rules. Each one cost a
debugging session; most name the map spot that showed it. They were the "Things that will
bite you" list in `CLAUDE.md` until 2026-12-26 and are sorted by topic here, word for word.

How to read them:
- A spot is written map and sector: E2L7 402. `A -> B` is a link or a move from sector A
  to sector B.
- Names in backticks are functions, fields and constants in `source/netduke32/src/bot_*.cpp`
  and `dukebot.cpp`, as they were when the note was written. Grep before relying on one.
- STn is a sector lotag (ST20 a ceiling door), SEn a sector effector's lotag (SE31 a floor
  mover).
- The story behind a note (what was measured, what was tried and dropped) is in the dated
  sections of `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`.
- Add a new note under its topic. Say what the engine does, where it showed, and which
  function holds the rule.

Units, as the notes use them:
- One height unit is 256 z, and z grows downward. A 45-degree floor has slope (heinum) 4096:
  16 units along it are one height unit.
- A player's box is a square, 164 from the centre to a wall (`PLAYER_WALLDIST`); getzrange
  looks at 163.
- A standing eye is 40 units over the floor, a crouched one 18. A step is 20 units
  (`PLAYER_STEP_HEIGHT`, which is already in z).
- A jump clears 83 to 84 units at most. A run covers about 170 units a tick.

## Doors and locks

What open, shut and moving mean for each kind of door, which door a link carries, and what a bot does at a lock.

- Swing doors (ST23 + SE11) keep their heights as they turn: open means lotag bit 0x8000,
  turning means an SE11 with the door's hitag has T5 or T6 set, and Use on an open one shuts it.
  SE11 stops turning while any player is within 128 of a panel wall. Links across where a
  panel stands when open are in `g_nav.linkSwing` (A* skips them while it is open);
  `navquery.py` marks them. clipmove keeps a player's box (a square of walldist), not a circle,
  off a wall, so a panel open at 45 degrees takes 232 units beside it (`Nav_PanelNear`); a
  swing door's `STUCKL` line is followed by `STUCKS` with where its panel stands. A node with
  every link out marked keeps those leading away from the panel (a bot there when the door
  opened must get out), and `Nav_BridgeGaps` tries pairs between a panel sector and its
  neighbours' neighbours for a way past the open panel.
- ST20 ceiling doors open only up to the nearest neighbouring ceiling above their floor
  (`nextsectorneighborz`); in a crawl space that is under a standing player's headroom, so open
  means the headroom reached that ceiling (`Path_HeightDoorLow`). Use on an open one shuts it.
- Sliding doors (ST25 + SE15) keep their heights too: open is lotag bit 0x8000, moving is
  the SE15's T5 (`BotNav_SlideMoving`). An ST25 sector without an SE15 is the doorway the
  panel slides out of; Use on it does nothing.
- Star doors (ST9, ST26) keep their heights too: Use moves the panels' middle points off the
  centre of the sector's points by animating wall x/y. Shut means a middle point sits on the
  centre (`BotNav_StarDoorShut`); moving means one of its walls is animating.
- A flat ST27 sector (no headroom) with an SE20 is a wall that pulls back to open a gap in the
  sector beside it (E1L2 81/82); with an activator it is a remote door.
- A swing door can be a row of bars or a pane of glass: an ST23 sector with an SE11 that is a sliver as high as the room,
  with a blocking masked wall (E1L3's cell doors 319 and 322, the only ways out of two spawn rooms; 11 doors in 5 maps).
  Opening a door by its heights does nothing for those, so `Nav_OpenDoors` clears the block bit on such a sector's walls
  for the build (`navBarWall`, put back by `Nav_RestoreWorld`). `mapinfo.py`'s wall dicts carry `cstat` and `overpicnum`;
  a split report's `blockwall:W/915` names a blocking wall with bars over it.
- Use works a swing door only from outside its sector. A swing "door" can be a slab of floor a step high (E1L3 306, over
  the mouth of crawl space 379): a bot on the shut slab steps off away from where its link leads and presses from outside
  (`BotPath_MoveToInner`'s door block; only on a panel higher than where the link ends, not in E3L7's pen).
- The follower's "a swing panel stands across my next links" check must allow what A* allows (`Path_LinkUsable`: the
  first link, by a bot in the panel's sector or from a start node in it). A plan made and dropped every tick shows as
  `STUCKW` lines with `planned 0 ago` and no `STUCK` event.
- A start node whose every link out crosses an open swing panel (`Path_NodeBoxedIn`, `astarStartBoxed`) may take one of them:
  the bot is in the panel's clip band already and the replica walks out (E4L1's closet 23 behind swing door 24: 63 confined
  seconds in two seeds). Set it wherever `astarStart` is set (A*, the cost field, `Path_NodeHasWayOut`).
- The same skip takes a bot past a door that stands open (`Path_IsOpenDoorWalk`): out of E4L8's teleporter booth 277
  a bot was inside door 278 for one tick, 51 units from the door's node, turned back for it outside, overshot into the
  booth and was teleported again, up to four times. Past means: the walk to a waypoint beyond crosses no door, and the
  walk back to the node before the door's link crosses that door. Not for sliding panels, flat stretch walls, force
  fields or a swing door while it turns (the walk test does not see those as a sector on the way).
- A walk that only brushes a shut door's face (inside `PLAYER_WALLDIST + 16` of a wall that faces a door sector, `Nav_IndexDoorFaces`,
  `Nav_BandDoorsAt`) is tested again with that door shut and carries it when it fails (E2L8 510 beside card door 88). A reverse walk is
  tested, not copied, when the forward one had no door but brushed or started near one. `bot_nav_why n<a> n<b>` prints
  `stand: R (door D, near door N, drop U)`.
- A link records one door. When it touches several it keeps the one most likely shut:
  any door it enters, passes or brushes beats a one-shot room, which beats the door it starts
  in (`Nav_DoorRank`; a reverse walk copy is re-tested when its door is one of its ends).
- A link records one door plus up to two further ones (`g_nav.linkDoor2`, `Nav_MarkSecondDoors`): switch-operated height
  doors whose face it crosses or ends within a player's width of (doors in a row, E3L2 40/41/42). Shut, they lock the link
  like its own door (`Path_Door2Shut`).
- A bot plans around up to four locks it gave up on (`giveUpSect[4]`, `Path_GiveUpOn`; a remote door's give-up covers
  the other doors its switch opens) and waits a second before the next detour. With one slot and a ten-second wait it
  stood pushing at the next shut lock on its path: a third of all stuck events on locked links. `STUCKW`'s `giveup`
  shows one of them.
- A bot on a blast trip (`blastSect >= 0`) plans through no locked link (`PLANCUT` reason `locked-blast`): the switch detour is off then.
- A force field's "door sector" is the room on one side of it, so the rules for a bot standing inside a door (links out
  of a lock's own sector are free) do not hold for fields (`Nav_IndexLockReach`).
- Shut-in nodes (`g_nav.nodeShutBy`, `nodeShutGate`, at the end of `Nav_ComputeTraps`; `nav: N nodes shut in behind
  sect S` with `bot_debug 1`): no trap, but every way back to the spawn most of the map drains to passes a lock that
  opens only from its other side (E2L1's pool behind its force fields; E4L3's region behind ceiling door 20, which shuts
  by itself and has its touchplate outside). When a live player stands on one and the lock is shut, one bot outside sets
  out for the lock's switch at once (`BotPath_OpenLock`, `FETCH` log line) and does not go in. A bot shut in patrols
  what it can reach, looks again every 5 s, and waits at the node just inside the lock while a bot is on its way to
  the switch. Reports since 2026-12-26 count a bot shut in behind a shut lock as stranded, so stranded seconds from
  older reports are lower by that much (E4L3, E1L2: bots that were "confined" were not counted).

## Floors, bridges, trains and turnstiles that move

Sectors whose shape or height changes during a match, and the state the graph is built in.

- ST30 bridges turn (90° by default) about their pivot and move their floor to the SE0's z
  when their activator fires. The graph is built at rest; links the bridge blocks when out are
  in `g_nav.linkSwing` with the swing panels, and a bot goes to the bridge's switch to turn it
  back (`BotNav_BridgeAtRest`). Gates are the exception (`BotNav_IsGate`): a group of ST30
  sectors with no headroom at rest (E2L5 159/160) blocks the way until turned out, so the graph
  is built with them out, `linkSwing` holds the links they block at rest, and a bot goes to the
  switch to turn them out (open = SE extra 1). Touchplates with a hitag fire that many times, then never.
- SE31/SE32 movers don't snap to their target: they stop within about two steps (`yvel`)
  of it. With an ACTIVATOR they are two-state doors (`Nav_MoverStates`; the build opens the
  state with more headroom). With only a MASTERSWITCH they move once (one-shot rooms,
  `BotNav_IsOneShot`): the graph is built at their final heights and their links are shut
  until the room has arrived. Door-tile walls (`CheckDoorTile`) with a lotag are switches.
  An SE31 carries the sprites on its floor, so where the build stands a floor at another height
  it moves the blocking sprites with it (`Nav_CarrySprites`; E1L2 85's stage and its dancers).
- A link that ends in a one-shot room which has yet to arrive is shut whatever door it carries (`Path_LinkUsable`;
  E3L6's platform 68, 128 units up until touchplate 5534 lowers it: 36 jumps onto it carried the C-9 wall 81 instead).
- Floors that give way: A_Spawn holds a TOUCHPLATE's sector floor at the sprite's z (map floor in T3) until it is stepped on, for
  good with hitag 1; an SE2 earthquake sector starts level (map slope in T6) and tilts 16 a tick for 95 ticks after its MASTERSWITCH,
  so slopes over 1,520 stop there. `Nav_SettleQuakes` builds such sectors in their final state (`nav: sect N gives way` with
  `bot_debug 1`; E2L8's corridor 538/539 becomes a ramp into the caves, 20 sectors on 10 maps).
- Floors an ACTIVATOR moves between two heights with standing room at both (E1L4's dock water 333/45/1/334, raised 136
  units by the dip switches in 116 and 303; 51 sectors on 14 maps): their nodes carry `NNF_FLOAT` and follow the floor
  (`Nav_IndexFloats`, `BotNav_UpdateFloats` once a tick; `nav: sect N has a floor at A or B` with `bot_debug 1`). It is the
  one place the graph changes after the build. The links stay as built: ways the other state opens are not in the graph.
  Not for a floor a MASTERSWITCH moves once (E3L9's pit 7: level with the arena, its nodes would be start nodes with no
  way out but jetpack links).
- A train's walls count for the fixed nodes around it (`BotNav_TrainBlocks`, `BotNav_FrameWallBetween`): E2L2's shuttle
  157 rides once (its touchplate fires a single time) and then stands at the far station on the track's own nodes. A
  fixed node in the clip band of a solid or blocking wall of the car is out of use (start node, link end, partner), and a
  stored link between fixed nodes with such a wall between its ends is refused (`Path_FrameLinkOk`). The track nodes under
  the car clear of its walls stay: the way out of its open front runs over them. Not for turning sectors (SE0).
- Turnstiles (`Nav_IsTurnstile`): an SE0 rotating sector with standing headroom and blocking red walls (E3L6's crosses 2 and
  19, E4L4's five pairs of arms) pushes a player round. For the build its walls stop blocking, the sectors next to it are
  sampled after that, and its own sector gets no nodes (they would turn with it). A bot walks at the arms and is carried
  round; replans and feeler avoids inside a turnstile are normal. A split report's `blockwall:P/O` is the blocking wall's
  picture and overpicture, not a wall number, and `bot_nav_why n<a> n<b>` tests one pair of nodes.
- Fence doors (`g_nav.sectSEDoor == 2`, `sectFenceZ`, `BotNav_FenceShut`): an SE31 floor with an ACTIVATOR carries
  everything standing on it (sprites with zvel 0), so bars on a strip of floor that a switch sinks are a gate (E2L2 232
  between 133 and 230, opened by shooting switch 290; E4L3 136-146; E3L1 147; 17 on 9 maps). The build sinks the fence,
  samples the sectors beside it after that, and the links across carry the strip as their door; shut means the floor is
  not at `sectFenceZ`. The build log prints `nav: fence door sect ...` with `bot_debug 1`.
- A platform strip (ST16/ST17) with an ACTIVATOR and a fence standing on it is a fence door too (`Nav_MoverStates`;
  E1L5 187: bars the length of a passage that an access switch sinks 64 units). `Nav_SectLotag` gives 0 for it, so it
  is no lift; moving means a floor animation (`BotNav_SEDoorMoving`).

## Switches and puzzles

How Use and shots reach a switch, combinations, dials, and switches that need another switch first.

- Use probes straight ahead (P_CheckSectors), so a bot must face a door or switch to press
  it: the path code sets `faceUse`, which beats combat aim.
- Dip, hand and other switches that flip on a hitscan hit (CheckShootSwitchTile, and the
  sprite needs CSTAT_SPRITE_BLOCK_HITSCAN) can be shot: a switch Use reaches from no node gets a
  stand node a few sectors away from which a shot hits it (`NavSwitch_t.shoot`, E2L2 290 in its
  slot). The lock reach at the build (`Nav_IndexLockReach`) runs in rounds: a lock whose switch
  is reached only through another lock counts once that lock is opened, but never through its own.
- Switch combinations (dip, tech and alien switches sharing a lotag): a press toggles one and fires
  the lotag only when every OTHER one shows the picture its hitag asks for (0 the first, 1 the
  next), so k switches out of place take k presses. A detour presses only one out of place
  (`Path_ComboPressOk`), and two bots never press one toggling switch in the same tick
  (`Path_ClaimSwitchUse`: every bot's input for a tick is made before any of it runs).
- Dials (MULTISWITCH, pictures 146-149): a press fires lotag + position (0-3), then moves on one. `NavSwitch_t.dial`,
  `BotNav_SwitchFires`; a detour presses until its door moves. A door with a plain switch of its own never takes the dial
  (E3L2's vault doors 40-42: the dial toggles two or three of them at once).
- A sprite switch that Use reaches from none of the 16 nodes nearest it (on the face of a platform, E3L2's dips) gets a
  stand node from the niche and far searches, often one to shoot it from.
- A switch's stand node must have a link ending on it (`navLinkedTo` in `Nav_AddSwitch`): nodes in a wall's clip band can
  have links out and none in. E2L1's teleporter booths 72 and 73 are all pad, so a bot that lands there is held on the pad
  and leaves only by the door, which the booth's own dip switch opens (lotag 52, four switches, both doors at once).
- A switch on a floor that another switch moves (`NavSwitch_t.riser`, `riserLotag`, `riserZ`): a sprite switch with no
  place to press it from gets a second look with its sector's SE31 and everything else that activator runs in the other
  state (E2L1's tech switches 73-76 for the force fields: in a slot of the control room 297's wall, on riser 278 behind
  panel 280, both moved by light switch 17 behind the C-9 crack 234/235). It is live while its riser's own switch is; the
  detour presses that first (`RISER` log line), stands by while the floor moves, then presses.
- A switch's stand node can rest over its sector's floor (on a sill beside it, on a sloped floor's edge):
  `NavSwitch_t.standOver`, so `Path_SwitchLive` judges Use reach from where the bot will stand (E4L7's access switch for
  door 60 was "dead" by 8 units). `nav: switch ... units over its sector` with `bot_debug 1` (45 switches).
- A bot held up within 256 units of a switch's stand node for 15 ticks presses from where it stands (`heldUp`; E4L2's switch 7,
  stand node in a wall's clip band).
- A sprite switch whose top is under 3 units over the floor is in the floor (`Nav_SpriteUseReach`, `Path_SwitchUseReach`):
  a crouched player's lowest Use probe runs 2 units up (E4L1's dip switch 155, level with the pad it is sunk in; now
  pressed crouched from the corridor 574 units off).
- Water that rises once (lotag 1 or 2 sectors with an SE31/SE32 and a MASTERSWITCH, no ACTIVATOR) is a one-shot room built
  flooded (E1L4's submarine: touchplate 122 floods it when a player first stands in 540, and the hatch 240 is over the water
  until then). Use under water is a level hitscan from a unit over the eye (`A_CheckHitSprite`, within 1280), since neartag
  stops at the first tagged sector edge and every underwater sector is tagged (`Nav_UseFinds`). A switch over or under a
  swimmer is a swim switch (`NavSwitch_t.swim`): the bot swims to its height at the stand node and presses Use. A switch is
  never shot at a pitch a player cannot look (`NAV_SHOT_MAX_VZ`).

## Breakables, props, glass and fans

Things a bot has to shoot or blast out of its way, and what the build does with them.

- An SE13 with angle 512 moves only the plane nearer its z, so a "sealed" breakable can be a
  raised floor with a walkable top (E4L11's crater is a rock 76 units over the floor around it;
  bots jump onto sector 211, raised only 12, and walk across). A crack (CRACK1-4) goes off with a
  pipebomb's blast radius and sets off every other crack its blast reaches, a few ticks later.
- Pipebomb blasts (`Path_PipebombBlast`): a short press throws a bomb about 1,270 units on
  level ground; the game swaps in the detonator after the throw (PIPEBOMB_CONTROL remote).
  Anyone not full picks up a resting bomb within 788 units, its owner too.
- Weak breakable props (`BotNav_IsBreakProp`: phones, lamps, mops, food, nuke barrels, rubber cans; blocking upright
  actors with 1 to 10 health) are hidden for the build like fans, since a node on a prop's top floats once it breaks,
  and a bot shoots one in its way (`FAN` log line). The game moves barrels and cans from STAT_ZOMBIEACTOR to
  STAT_STANDABLE once a player sees them, so both lists count. Nothing but aiming sets a bot's pitch, so a bot with nobody in sight levels it.
- Trash cans with something in them (`CANWITHSOMETHING` 1-4) break at any hit and are props to the build like barrels
  (`BotNav_IsBreakProp`): their tops, 31 units up and about 970 across to getzrange, held nodes that float once one is
  shot (E3L11 200).
- A fan lying flat over a jump's take-off leaves no room to jump (56 units); the build hid it, so the bot shoots it
  (`Path_FanOverhead`, E3L1 118: fan 157 at the ledge's height).
- A floor-aligned sprite at the bot's feet is never a fan in its way (`Path_BlockingFan`; E2L7 294: a bot shot out the
  floor grate of the vent tube it was crawling through).
- A prop that moves ahead of a bot never stalls it (E1L4's conveyor carries a nuke barrel up shaft 282 at 8 units a
  tick): a bot on the ground moving under 24 units a tick looks for a prop in its way at once, and lets go of one that
  has moved 256 units further off than when it took aim (`fanDist`).
- Glass panes (`BotNav_GlassWall`: a two-sided blocking masked wall with GLASS or STAINGLASS1 over it; 101 on 17 maps)
  break at any hit and stop blocking. The build takes their block bit off with the bars and turnstiles (`navBarWall`),
  and a bot whose next step runs into one stands and shoots it (`Path_GlassAhead`, looked for only in sectors within two
  of a pane; `GLASS` log line; aimed at the pane's nearest point, `BotMove_t.aimWall`). E4L4's gate fields have their
  outside switches in ticket booths behind glass at the back of a counter.

## Steps, walls and clip bands

Where clipmove, pushmove and getzrange disagree, and what that does to nodes and sweeps near walls and fences.

- A 20-unit step (`PLAYER_STEP_HEIGHT`) only works with the eye exactly at its height, and the
  engine lets the eye rest up to 510 z units (2 units) low, so the build replays rises over about
  18 units with the replica from a low eye (`NAV_EYE_SETTLE`) and makes them jumps when the walk
  fails. An eye 511 low is not at rest: it rises 256 in the next tick, before clipmove. Sprites
  count too: getzrange stands a player on a blocking sprite's top anywhere in a square of
  walldist + clipdist*4 around it (E1L1's hydrant 215, 19 units high and 584 across).
- pushmove leaves a player (and a node) anywhere 160 to 164 units from a wall, but clipmove holds a moving
  player 164 away and ignores a wall's line for a move that starts on or behind it. A replica test
  from a node in that band can slip through a wall no moving player passes (E4L3 47's ledge). The
  jump test starts from pushmove with `PLAYER_WALLDIST + 5`, at 165 or more.
- A sweep that starts exactly on a wall's clip line (164 units out) is behind it to clipmove, which then ignores the wall,
  while a moving player is held at 165. `Nav_SweepStart` pushes a start to 165 (E4L1 60: crouched "walks" up a 20-unit ledge
  from nodes 164 out; about 1,700 false crouch links went and 2,200 jumps came). In a corner clipmove may name the solid
  wall beside a ledge, so a blocked walk is jumpable when its stop is up against any ledge wall (`blockSect`).
- A bot on a walk link that has made no progress for 8 ticks jumps when what stops it is a wall with a floor 16 to 72
  units over its feet behind it (`Path_LedgeAhead`): an exact 20-unit step the sweep climbed by a tick's luck (E2L3
  503 -> 288), or a rim around a place its path never meant it to be (E3L7's pen 62/63).
- `Path_LedgeAhead` also jumps a low upright blocking sprite (E1L1's hydrant 215, 19 units high).
- A wall-aligned blocking sprite (bars, a fence) holds a player 116 units off in front and 58 behind (clipmove offsets
  its line by walldist turned 45 degrees, and halves that for a player already past the front line); a one-sided one
  (cstat 64) blocks only from the front. Nodes sampled inside that band walk out both ways and are junk: links "through"
  the fence start or end on them. Rejecting every such node cut real-looking connectivity on E2L6 324, E4L2 68-71,
  E3L8, E1L5 187 (design doc, sixth batch), so only fence doors are handled.
- No walk or jump link crosses a blocking wall-aligned sprite (`Nav_BarsCrossed`, `Nav_IndexBars`): a node on a fence's
  line or in its clip band is behind the fence to clipmove, so the replica walked through (E4L2's dog cages 68-71: bots
  pushed at the bars for the ammo inside). The nodes stay; only links across go. Vent grates, panels and fans are left
  out (the graph runs through them and a bot shoots them, `Path_IsFan`), A_Spawn makes every MASKWALL1-15 sprite block
  whatever the map says, and a jump is refused only when bars cover every eye height from its top to its lower end.
- A one-sided blocking wall sprite (cstat 64) is passed from behind, and a player gets onto its line only from behind,
  so `Nav_BarsCrossed` lets a link start on the line (E2L7 366: the side rails of the lower bunks, the way off a bunk).

## Shallow water and swimming

- Shallow water (ST1) holds the eye 17 units over the highest floor nearby, and the pushmove
  before every move (flordist `PLAYER_STEP_HEIGHT`) puts a wading player back 160 from any ledge
  more than a curb high. Only a tick's move longer than that gets out: a fast run straight at the
  wall (E2L6 292 -> 122), never one at an angle (E1L3 459 -> 434). The walk sweep doesn't model
  this, and getzrange gives a wading bot the ledge's floor, so it "reaches" ledge nodes from the
  water. Making those walks jumps was tried and not kept (design doc, 2026-12-09); instead the
  follower hops: wading on a walk link with a floor more than a curb higher within 256 units
  ahead, it presses jump (`case NL_WALK` in `BotPath_MoveTo`'s link switch).
  `bot_simwalk` replays a walk tick by tick from any spot.
- A wader's jump at a bank that runs at an angle is cut short and lands it on the bank's lip, its centre still over the
  water; a second jump from the lip gets clear. `Nav_TestJumpInner` tries that for take-offs in shallow water (delay modes
  100 and 103: let go of jump for a tick whenever back on the ground, 64 ticks) up to `NAV_WADE_HOP_MAX` (48 units; on E2L9's
  64-unit ledge 16 -> 161 the replica made it and no bot did). E4L7's river 217 -> bank 216 was the only way back from a
  region of 7,986 nodes with three spawns. `bot_simwalk ... [ticks [jumpFrom jumpTo [every]]]` holds jump in the replica.
- Over shallow water the game ends a jump after four ticks while the eye is under 56 units over the water's floor, so a jump begun
  at the water's edge is cut at about 12 units. A jump up of 24 to 71 units from dry ground across such water takes off 300 (or 200)
  units behind its node, from a standing start (`shore` in `case NL_JUMP`; E2L9 39/15 -> 161 across pool 16).
- Under water the height to an underwater waypoint counts in the progress measure (`swimGap` in `BotPath_MoveTo`):
  sinking to a pool's floor after a dive takes up to 80 ticks. Over an underwater node with a swim link next, the
  follower goes on from any height above it.
- A swimmer's nearest node can be one of the sector beside it (height counts for little under water): when that is a trap
  node, `Path_BotNode` takes the nearest node of the bot's own sector instead (E1L4's sealed tanks 54-56 beside the
  flooded sub's rooms). `bot_mark`'s "goal x y z" is a fixed position per bot, not the goal; trust `goalnode`.
- A swimmer is held 4 units under the lowest ceiling getzrange reports, and a tunnel or window beside a pool counts while
  the eye is between its floor and ceiling: beside one a swimmer never gets within reach of the surface. A surface link
  is made only where no such ceiling is in the way at any height from the node up (E3L7 143/147: bots pinned for good
  with jump held; `Nav_BuildTransportLinks`).

## Sprite walkways and platforms

Floors made of blocking flat sprites: grates, bridges, tubes, platforms in the sky.

- Sprite walkways: a row of blocking floor-aligned sprites 24 units or more over the floor is a second floor
  (E2L7 402's grate bridge over the slime). `Nav_SampleSector` samples nodes on them, a walk that ends on one above
  its target fails (also where getzrange reports a floor beside it at the same height: E4L1 23's grate level with a
  vent), and slime hurts only within 16 units of the sector's own floor (`Nav_HazardAt`). clipmove's portal test knows
  only sector floors: off a sprite floor a crawl space's mouth is a step up, which a crouched eye (18 units) is too low
  for and a standing one too high, so the build finds a "jump" that ducks on its way in and the follower ducks on the
  same tick even when the jump never leaves the ground (E2L7 294 -> 345).
- On a sprite bridge the game clips with a step height of 4, not 20 (`p->spritebridge`, as in shallow water), and the
  walk sweep does too (`bridge` in `Nav_TestMoveInner`). A flat sprite lying exactly at the standing eye's height (40
  units up) is neither floor nor ceiling to getzrange: `Nav_TryAddNode` probes again from the crouched eye, so the nodes
  under it are crawl nodes (E2L7 294's vent tube across the canyon, one-way before; E4L9's tables 695-705). The ledge
  guard takes a hurting floor for danger only where no sprite walkway is the floor there (`Path_DangerAt`; bots crept onto
  E2L7 402's bridge in stops and starts).
- From a point exactly on the line between two sectors getzrange can miss a floor sprite lying across it, and walk tests
  between grid nodes step onto such lines: on a sprite walkway the sweep looks again 8 units on and to each side before
  it believes a hole (E2L7's grate bridge 402/403: a "drop" through the bridge that no player falls).
- `Path_AtNodeHeight` takes the sector floor under the centre only where the bot stands on a sector's floor (a ledge's
  edge), under 48 units over it, or on a sprite the graph has no floor on (no node at its feet's height within 320 units in
  its sector or the sprite's): a fence's top (a wall sprite's top is a floor to getzrange, E4L2 125), a prop, another
  player's head (the harness's idle player 0 is stood on now and then). On a walkway of sprites a floor node below is not
  reached. Five simpler rules failed (design doc, eighteenth batch); change this only with a full sweep.
  `p->spritebridge` is not set on every tick a player stands on a sprite's edge: compare
  `actor[].floorz` with `p->truefz` instead.
- A drop whose take-off node stands on a sprite is steered 256 units past its node while the floor under the bot is still
  up (`dropPast` in `BotPath_MoveToInner`): the box rests on a sprite's edge until it is clear of it.

## Jumps

- Level and downward jump links (sills, windows, gaps) are made only by the joining pass
  (`Nav_JoinComponents`, `navJumpAnyHeight`), where they connect cut-off parts: made
  everywhere they added stuck events where a walking route already existed.
- The game starts a jump only on a fresh press (`jumping_toggle` is set at take-off and cleared by a tick without the
  key) and only with over 56 units between floor and ceiling. A jump hold that finds the toggle still set on the ground
  lets go for a tick (E1L3 459: a key held from a swim up never jumped at the pool's rim), and a bot stalled under a roof
  that low goes back to the take-off (`lowRoof` in `case NL_JUMP`). `STUCKJ` follows a jump link's `STUCK` line: distance
  and height to the take-off node, the room to jump in, `jumping_counter`, the hold.
- A jump's landing node counts as reached only within the rise less 4 units of its height (the usual 28 let a bot under
  a 24-unit ledge skip the jump and push at it). A sweep whose centre is over a hurting floor with only the player's box on
  the rim marks the link hazard (E4L8 pool 171). A bot in a pocket too narrow for nodes takes its start node from the
  nodes around its sector's neighbours (`Path_BotNode`, E4L11 89). A bot inside an open swing door's sector plans across the
  panel links also when its nearest node is in the sector beside it (E1L3 306: 717 failed plans).
- A jump ends eight ticks after take-off (`jumping_counter` 1280): the eye rises about 63 units and clipmove wants it 20
  over the landing floor, so 83 to 84 units is the most a player can jump. A take-off while moving down a slope (the game
  takes its falling branch on the third tick) or with the eye dipped from a landing loses a unit or two. Jumps of
  `NAV_TALL_JUMP` (72) or more are proven at the build with `BotSimState.jumpHandicap` (`NAV_JUMP_HANDICAP`) and taken only
  from within 48 units of the take-off node, standing still, the eye at rest (`tall` in `case NL_JUMP`).
- Stepping stones (`navJumpStone` in `Nav_JoinComponents`): the joining pass also tries jumps from a raised floor across a
  lower neighbour to another raised floor around it (E1L5: off the platform 34 in pit 227 onto the ledge 38 on its rim, 800
  units, the pit's one way out). Such a jump is proven from a standing start, with the tall-jump handicap, and again from 24
  units behind and ahead of the node (`NAV_STONE_SLACK`); proven from the node alone, bots fell short on most of them. Its
  link carries `NLF_STANDJUMP` (the "press jump" bit, which means nothing else on a jump link; `navquery.py` prints it as
  `jump[pressjump]`): the follower slows down toward the take-off node, takes off within 20 units of it nearly standing
  still, and replans when it is down in the gap. `LONGJUMP` (`bot_debug 1`) logs each take-off.
- A take-off at a run down a steep floor is no jump (the game's falling branch), and every 16 units down a 45-degree
  slope make a jump up a unit higher. An upward jump of 48 units or more from a node on a steep floor
  (`BotNav_SteepFloor`) is taken like a tall one: within 24 units of the node, nearly standing still (`steep` in
  `case NL_JUMP`; E1L5's ramp 282).
- A jump link from a crouch node (on the lip of a counter under a low opening) is the jump key held while the player
  walks across: the game starts no jump with 56 units or less of room. The follower holds the key and never walks back
  to the take-off (E4L4's booths: bots walked to and fro at the counter).

## Drops, ledges and the ledge guard

- A walk whose sweep ends on a ledge with its target below is a drop (`info->maxDrop` at the end of
  `Nav_TestMoveInner`): getzrange's box keeps reporting the ledge's floor within the clip radius of its edge, so the sweep
  saw no fall and the "walk" got the ledge guard (which brakes only walks) in its way, or was a deadly fall (E2L4: the
  balconies 240/284 over the reactor pit, 1,448 units). About 108,000 walks became drops and 2,900 deadly ones went. A
  fall into an SE7 sector that does not cross the effector's height is a plain drop too (E1L5 326).
- A drop needs somewhere to step off: a walk that ends over its target on an overhang (a bridge's end at a wall, a
  platform sprite wider than its sector) is a drop only if going on the same way for up to 512 units the floor falls away
  (`NAVFAIL_LAYER` otherwise; E2L7 403, E4L4's platform 174, about 4,000 drops onto nodes under platforms).
- A drop needs a target that is not under the walkway it starts from: a narrow getzrange at the walk's end must see a floor
  more than 24 units down (`under:` in `bot_nav_why`), and a drop of no length (a node on a platform, one under it at the
  same spot) is none (`Nav_TestMoveInner`; 1,100 drops went, E2L4 51/52 and E4L9 347 most).
- A node in a hurting-floor sector that stands over the floor on no sprite is on the pit's rim (the player's box
  rests on the floor beside it): it is marked NNF_HAZARD, since the ledge guard reads lava ahead and brakes, and a
  planned walk into a hurting floor never gets past the guard's momentum check.
- The ledge guard's sprite-walkway exception needs a floor sprite under the probe: at a pool's rim getzrange reports the
  rim's floor, and a bot let off the brake there creeps in (`Path_DangerAt`).
- The ledge guard on a rim (the box on the ledge, the centre over a deadly drop): a move back toward `safePos` is never braked,
  since the brake reverses the input and would push outward (E2L4's ledge 238: a bot twitched on the spot for 17 s). On a
  planned walk or crouch link that carries damage, a hurting floor at the bot's own height is no danger (`levelOk`; E4L8's rail
  317 before door 138); a pool under a rim still is. `Path_SkipAhead` takes no skip across a hurting floor or its rim.
- The ledge guard's airborne steer-back (`BotPath_LedgeGuard`) goes to the last safe ground only within 1,024 units:
  after a fall through a warp that ground is where the fall began (E4L11 399's sky: bots steered off the platform).
- The guard's probes are 32 wide, the game's box 163: a probe on the last stretch to a planned walk's waypoint (within
  the box's reach of the node, at the bot's height) is no danger (`planned` in `BotPath_LedgeGuard`; E4L11's platform
  615). A crouch link with damage that ends over 64 units down is a drop to the guard (window 405).
- The ledge guard on a rim, second case: a planned walk at the bot's height whose waypoint is itself over the drop to
  the guard's probe (a node off a sprite platform's corner, the box still on it) is not braked on the way to the node
  (`rimWalk` in `BotPath_LedgeGuard`; E4L11's sky platform in 399, where a bot that landed on the rim twitched for 30 s).

## Warps, teleporters and the jetpack

- A warp a player falls into from a node outside its sector (E3L11's pit 62, E1L1's roof vent): once a bot has set out
  from the start node it stays on the way (`BotPath_t.warpCur`/`warpTick`), and on the warp's side it steers for the SE7
  in the warp's sector, never for the far node's spot, which can lie within the box's reach of the rim (`fallIn` in
  `BotPath_MoveToInner`).
- A jetpack link onto a ledge that is a door's own sector carries that door (E3L5 148, a ceiling
  door up a wall that a touchplate opens), and a flight counts as progress only while the bot
  moves: hovering under a door that shut is a stuck event like any other.
- A jetpack flies at `BotNav_FlyEye`: 16 units over a standing eye on the ledge, but never nearer the take-off's ceiling than 19
  units (the game holds a flying eye 18 under it; E3L10 75 -> 85 hovered for ever under a roof 49 units over the ledge).

## The graph build

What the build hides, moves or joins. Most of the sections above have build rules of their own.

- With monsters off (or above the skill) A_Spawn leaves each monster as a ghost: no size, STAT_MISC, deleted by the first
  tick, but still blocking when the graph is built, with no height. That made a platform at its feet (E4L4 371: a "walk" up
  a 32-unit ledge onto a drone's ghost, bots pushed at the ledge and replanned twice a second) and a bar across crouched
  sweeps. `Nav_HideFans` hides them with the fans and props.
- GAME.CON's HOTMEAT and SPEAKER block only once their code has run (cstat 257 and 289), which is after the build:
  `Nav_HideFans` makes them block for the build (E4L1 370's slab of meat had nodes inside its clip box).
- Overlapping rooms (E3L10, E2L11: several sectors at one spot and one height): a walk or jump that ends at a node's spot
  one sector short of it has not arrived when a copy of the spot lies in that sector or one beside it and the node's own
  sector is more than two portals away (`Nav_OverlapsNode`; E3L10 had 1,900 jump links into a room's copy).
  `overlaplinks.py NAVDUMP [--hops N]` lists walk, crouch, drop and jump links whose sectors are far apart.
- The joining pass tries pairs two sectors apart when the sector between holds at most 2 nodes (ledge slivers), a walk
  that falls through one warp follows up to 4 more below where it comes out (E2L1's shaft 214 -> 169 -> 9 -> pool 20), a
  fall through a force field into a warp is no link, and a jump across a force field is tested again with the field on.

## Following a path

- `actor[].floorz` is set only by P_ProcessInput, so on the tick after a respawn or a teleport it is still the floor of
  the place left behind. `Path_FeetZ` falls back to the sector floor when it is more than a standing eye's height out
  (E4L8: a bot that died somewhere deep and respawned by the slime pool 171 took a pool node as its start, planned inside
  the pool and walked in). `STRANDED` (`bot_debug 1`) logs how a bot came to stand on a trap node: position, speed, health,
  waypoint, goal. A line with no speed at a spawn point is the stale start node of the life before, one tick long.
- A player respawns at the spawn point's height, which can be far under a lift that has left since (E2L3 398):
  `Path_FeetZ` in the air is never under the sector floor.
- A run covers about 170 units a tick, and a node before a jump, drop or crawl counts as reached only within 48: a bot
  can be past one without ever having "reached" it (E3L5 60/61, a crawl window 181 units deep between two rooms: bots
  came out the far side, turned round and pushed at the ledge). `Path_SkipAhead` skips past jump, drop and crouch links
  (no door or lift) when the bot stands on the ground at the height of a waypoint beyond them and a standing walk with no
  drop gets there; `SKIPPAST` log line. The walk test alone is not enough: at the foot of a ledge getzrange's box
  reports the ledge's floor.
- `mv.arrived` from `BotPath_MoveTo` can be the end of a detour (a switch's stand node), not the goal: check the distance before
  acting on it.
- A patrol spot whose plan found no way is left alone, with its whole sector, for two minutes (`roamFailSect`): a secret
  behind a breakable scored highest every time, and each failed plan is a second or two of standing.

## Player states and pickups

- A freezer kill leaves a statue: sprite extra <= 0, palette 1 and `dead_flag` unset (`P_HandleDeath`). It thaws with
  1 health (GAME.CON's THAWTIME) unless shattered; shattered, the sprite is invisible and Use respawns. `dead_flag`
  alone is not "dead": a frozen bot holds still (`DukeBot_GetInput`), and the reports count a freeze as a death.
- A shrunk player's `pos.z` is 24 units under the floor's height, its jump rises about 8 units, clipmove takes any floor over a
  unit higher for a wall, and it takes nothing (GAME.CON: `ifp pshrunk`). A shrunk bot (sprite yrepeat < 32) plans through no
  upward walk, crouch or jump link (`astarShrunk`; sloped floors excepted), drops a plan made at the other size (`planShrunk`),
  uses no feelers and no ledge jump, and has no item goal. `STUCKW` lines with the eye under the floor are shrunk bots.
- Pickups: GAME.CON hands a thing out only to the nearest live player, within 844 (`RETRIEVEDISTANCE`) in `A_FindPlayer`'s measure
  (|dx| + |dy| + |eye z - thing z + 28 units| / 16: up to 80 units under the eye or 24 over it), in sight from 0 to 41 units over
  the thing, and not in its first six ticks back (`ifcount 6`; `move` resets the count at the respawn). A bot that arrived and did
  not get it leaves it alone for three minutes (`noTakeSprite`, `NOTAKE` log line), at once when it is out of sight or out of
  height reach. `p->truefz` is the sector's floor also under a sprite walkway, and `on_ground` stays set under water: neither says
  a bot stands on the floor (`onFloor` in `BotPath_MoveToInner`).
- A RESPAWNMARKER is no goal: a taken thing worth waiting for is waited for by its own (invisible) sprite
  (`DukeBot_RespawnSlack`); the marker stands where a player often cannot (E2L1's atomic health, 64 units from a wall).

## Map facts and open spots

Places that are what they are. The full list of open spots is in the design doc's last section.

- E2L4's end area (ring room 85-94/256-265, balconies 240 and 284) has one Dukematch spawn and no way out on foot: a
  bot spawned there is stranded (a trap region) until it dies.
- E4L8's slime pool 171 (ST1, 64 units under its rim, underwater part 42/174) is a trap: bots that fall in swim about until
  the slime kills them, up to 105 s. A jump out of water must land on its target's floor (`layerOff` in `Nav_TestJumpInner`).
- E4L4's booth counters (167, 32 units of room): the 155 -> 167 portal lets a player in only with the eye 20 units over
  the counter and 4 under its ceiling, a band of 8 units. A crouched eye (18) is too low, a standing one pressed under
  the ceiling too high at the moment clipmove runs; the build's "jump" 9431 -> 14882 passes with the eye on its way down.
  A bot that jumps onto the lip in a fight stands there pinned (9 stuck events in one seed of eight; open).
- Open: E2L4 285. Bots plan through the reactor pit (hurting floor, 900 units down) and are held on its rim by the ledge
  guard. Counting a pit as reached only once down was tried and sent them in (design doc, eighteenth batch).
