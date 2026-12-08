# Duke Nukem 3D for the combat bot: engine, gameplay and weapons (2026-12-08)

This is background for phase 2 (combat). It collects what the bot needs to know about the
engine, Dukematch play, and every weapon, with the numbers it will use.

## How to read the marks

Every number carries a tag:

| Tag | Meaning |
|---|---|
| **[S]** | Verified in the NetDuke32 source in this repo. `src/` means `source/netduke32/src/`, `build/` means `source/build/`. |
| **[C]** | Verified in the CON files inside the user's Atomic `DUKE3D.GRP` (`USER.CON` define name, or `GAME.CON` actor and line). Only names and single numbers are quoted here. |
| **[D]** | Derived: worked out from [S]/[C] values by reading the code or by arithmetic. Not measured in a running game. |
| **[O]** | Verified in the original 1.5 game code, as kept in JFDuke3D (`player.c`). |
| **[M]** | Measured earlier in this repo (design doc, `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`). |
| **[W]** | Unverified, from the web. The number in brackets points to the Sources list at the end. |

Where the web and the source disagree, the table in [Web vs source](#35-web-vs-source-disagreements) says so. The source wins.

Units: Build map units. A full turn is 2048 angle units (1 unit = 0.176°). Heights are in
z-units, and 16 z-units equal 1 map unit (`sepdist` shifts dz right by 4,
`build/include/common.h:123`) [S].

---

## The ten facts that matter most

1. The game runs at **30 ticks per second** [S]. Every timing below is in ticks.
2. **A direct RPG hit on a player does 105–146, not double.** The "doubled on a direct hit" rule applies to monsters only. A player takes only the blast [S].
3. **Explosions hurt their owner at full strength.** Only the shrinker blast and the mortar skip the owner [S].
4. **There is no rocket jumping.** Explosion knockback is horizontal only, but strong: the slide is about 21 map units per point of damage [S/D].
5. **The shotgun, chaingun and devastator always spread** (±16 angle units). The **pistol and expander are exact** when the crosshair is on a target [S].
6. **Rockets and freeze shots move 322 units per tick.** That is only 1.66 times running speed, so they need a lead [S/D].
7. **Freezing does not kill.** A frozen player thaws with 1 HP after 138 ticks (4.6 s) unless someone shatters them. The shatterer gets the frag and an atomic health drops [C].
8. **A shrunk player is stomped automatically** by a full-size enemy who comes within 1400 units. Steroids cancel the shrink [S/C].
9. **Items respawn after 768 ticks (25.6 s).** The respawn marker turns yellow at 384 ticks and green at 576 [S/C].
10. **Armor absorbs 20–49% of each hit** (random), until it runs out [S].

---

## 1. Engine

### 1.1 Time, size and speed

| Fact | Value | Source |
|---|---|---|
| Game ticks per second | 30 (`REALGAMETICSPERSEC`), `TICSPERFRAME` = 120/30 = 4 | [S] `src/duke3d.h:255-262` |
| `GAMETICSPERSEC` 26 | Legacy constant; not the real tick rate | [S] `src/duke3d.h:265` |
| Player eye height above feet | `PHEIGHT` 38<<8 z-units = 608 map units | [S] `src/player.h:10` |
| Running speed | about 194 units per tick (5820 per second) | [M] design doc |
| Bot input cap | 2880 per axis | [S] `src/dukebot.h:8`, `src/dukebot.cpp:1088-1089` |
| Ground friction per tick | velocity × 53200/65536 (0.81); 0.69 while crouching or kicking | [S] `src/player.cpp:3710-3726`, [C] `RUNNINGSPEED 53200` |
| Gravity | `GRAVITATIONALCONSTANT 176` | [C] |

### 1.2 Sectors, walls and sprites (the parts a bot uses)

- The map is **sectors**: polygons with a floor height and a ceiling height. **Walls** are
  the polygon edges; a wall with a `nextsector` is an opening to the next sector. Line of
  sight (`cansee`) walks from sector to sector through these openings.
- Everything that moves or can be picked up is a **sprite**. Sprites live in status lists
  (`statnum`). The lists a combat bot reads [S, `src/duke3d.h:273-282`, `src/actors.cpp`]:

| List | Contains |
|---|---|
| `STAT_PLAYER` (10) | Player sprites (`APLAYER`). The holoduke decoy is also inserted here (see 2.6). |
| `STAT_PROJECTILE` (4) | Rockets, devastator rockets, freeze shots, shrink shots. Moved by `G_MoveWeapons` (`src/actors.cpp:3528`). |
| `STAT_ACTOR` (1) | Pipebombs (`HEAVYHBOMB`), moved in `G_MoveActors` (`src/actors.cpp:5298`). |
| `STAT_STANDABLE` (6) | Tripbombs, moved in `G_MoveStandables` (`src/actors.cpp:2384`, tripbomb near 2691-2860). |

- A player sprite's `extra` is its health. `pal 1` means frozen. `xrepeat < 24` (or
  `yrepeat < 32`) means shrunk [S].

### 1.3 Hitscan

Hitscan weapons trace a line at the moment of firing (`Proj_DoHitscan`). There is no
travel time and no range limit except the first wall [S, `src/projectiles.cpp:1244-1300`].

- **Width of a player for hitscan:** about ±148 map units around the sprite centre (face
  sprite, tile 40 wide, `xrepeat` 42) [D, from `build/src/clip.cpp` face-sprite test].
- **Spread** (`Proj_MaybeAddSpread`, `src/projectiles.cpp:256`): angle ±16 units (±2.8°) and
  `zvel` ±128 (about ±4 `horiz` steps) [S, `src/projectiles.cpp:566-567`].
  - **Shotgun and chaingun always get spread**, even when autoaim picked a target [S, `src/projectiles.cpp:1250-1251`].
  - **Pistol and expander are exact** when autoaim found a target, or (with autoaim off) when the crosshair trace hits a player or actor. Otherwise they get the same spread [S, `src/projectiles.cpp:563-616, 1291`].
- Spread at range: ±16 angle units is ±49 units of sideways error per 1000 units of range.
  A perfectly centred pellet always hits up to about 3000 units. Past that, edge pellets
  start to miss [D].
- Bullet damage is the weapon strength plus `krand() % 6` [S, `src/projectiles.cpp:1269`].

### 1.4 Autoaim and vertical aim

- Autoaim is **per player**: `ps->auto_aim`. There is no `ud.auto_aim`. A human's value comes
  from the menu (`ud.config.AutoAim`, default **2**) and is synced in a tick-aligned settings
  packet [S, `src/config.cpp:199`, `src/game.cpp:8285`, `src/net_tick.cpp` `Net_ApplyPlayerSettings`].
- Values: 0 off, 1 all weapons, 2 bullets (hitscan) only, 3 all weapons with a double-width
  cone [S, `src/projectiles.cpp:536, 416-419`].
- The cone is `AUTO_AIM_ANGLE` 48: ±48 angle units (±8.4°) [S, `src/duke3d.h:67`]. A
  target must be over 512 units ahead, inside a wide window around the player's view pitch, and
  hittable (`cstat` blocking and not invisible). The nearest one wins. The shrinker skips
  already-shrunk targets; the freezer skips frozen ones [S, `src/projectiles.cpp:407-500`].
- **Bots are created with `auto_aim = 0`** and `weaponswitch = 3` [S, `src/game.cpp:8556-8557`].
- With "all weapons" autoaim, a rocket remembers its target and explodes within 256 units
  of it (a proximity fuse) [S, `src/projectiles.cpp:1469`, `src/actors.cpp` ~3900]. With
  `auto_aim` 0 or 2, rockets get no fuse.
- **Vertical aim is `horiz`.** 100 is level; the range is about -99 to 299 (±57°). Hitscan
  `zvel` = (100 − horiz) << 5. RPG and freezer `zvel` = (100 − horiz) × 81. Shrinker × 98 [S, `src/projectiles.cpp:586, 609, 1360, 1440`].
  All of these give the same slope: **horiz = 100 − 8 · dz / dist**, with `dz` in z-units
  and `dist` in map units [D]. The current bot already uses this (`src/dukebot.cpp:622`).

### 1.5 Projectiles

- Projectiles are sprites in `STAT_PROJECTILE`. Each tick they move `xvel/2` map units
  sideways and `zvel/2` z-units up or down [S, `A_MoveSprite`, `src/actors.cpp:1284-1380`].
- **Hit box against a player:** a square of half-width 264 units (player `clipdist` 64 × 4,
  plus 8 for the projectile) [S, `src/actors.cpp:1369`, `build/src/clip.cpp:1188`].
- A projectile cannot hit its own owner directly. The freeze shot is the exception: after
  a bounce it can [S, `src/sector.cpp:2475`].
- RPG and devastator rockets move at half speed underwater [S, `src/actors.cpp:3885-3889`].
- Projectiles other than the RPG and the freeze shot bounce off mirrors. A shrink shot
  reflected by a mirror can shrink its owner [S, `G_MoveWeapons`].

| Projectile | `xvel` | Units per tick | Units per second | Source |
|---|---|---|---|---|
| RPG | 644 | 322 | 9660 | [S] `src/projectiles.cpp:1430` |
| Devastator rocket | 644 | 322 | 9660 | [S] same code path |
| Freeze shot | 644 | 322 | 9660 | [S] same code path |
| Shrink shot | 768 | 384 | 11520 | [S] `src/projectiles.cpp` shrinker case |
| Thrown pipebomb | 140–300 | 70–150 at release, slows by 5 `xvel` per tick | — | [S] `src/player.cpp:1913`, `src/actors.cpp` ~5300 |

### 1.6 Splash damage (`A_RadiusDamage`)

`A_RadiusDamage(source, r, hp1, hp2, hp3, hp4)` is in `src/actors.cpp:1081-1282` [S].

- The radius `r` is split into three bands:

| Distance from the blast | Damage |
|---|---|
| under r/3 | hp3 to hp4 − 1 |
| r/3 to 2r/3 | hp2 to hp3 − 1 |
| 2r/3 to r | hp1 to hp2 − 1 |
| r or more | none |

- Every weapon explosion uses hp1 = x/4, hp2 = x/2, hp3 = x − x/4, hp4 = x, where x is the
  shot's strength [S, `src/actors.cpp:2720, 2920, 4068, 5469`].
- For players, the distance is measured to the **eye point** (feet − `PHEIGHT`). It uses
  `sepdist`, a 3D estimate in which height counts 1/16 [S, `src/actors.cpp:1186-1188`].
  The blast also needs line of sight (`cansee`) to the player [S, line 1190].
- **The owner is not excluded.** Your own rocket, pipebomb or tripbomb hurts you fully.
  Only the shrinker blast and the mortar skip their owner [S, `src/actors.cpp:1175-1184`].
- Splash **sets** the pending damage; it does not add to it. So a direct rocket hit
  (which first adds the rocket's strength) is overwritten by the blast damage [S, line 1235-1238].
- **Floor shots:** a rocket that hits the floor right under a player's feet is about 570
  units from their eye point (inside the RPG's 593 core). At about 100 units sideways it
  drops to the middle band. The middle band reaches about 1000 units sideways and the outer
  band about 1650 [D, from `sepdist`].

### 1.7 Damage to players

The chain is [S]:

1. A direct hit adds the shot's damage to the target's pending damage (`htextra`, which
   starts at −1). So **direct hits lose 1 point per tick** [S, `src/sector.cpp:2535`, `src/game.cpp:3409`].
2. A blast overwrites the pending damage with the band value (1.6).
3. The player's `APLAYER` CON code runs `ifhitweapon`, and `A_IncurDamage` subtracts the
   damage from health (`sprite.extra`) [S, `src/actors.cpp:1690-1770`].
4. **Armor:** `P_IncurDamage` moves 20–49% of the damage (`20 + krand()%30` percent) to the
   armor. Armor drops by that amount until it is empty [S, `src/player.cpp:152-187`]. On
   average armor takes 34.5% [D].
5. **Knockback** (`P_Nudge`, `src/actors.cpp:1684-1688`): velocity += damage × direction.
   It is shifted left by 2 for rockets, pipebombs and other explosions, and by 1 for
   everything else. It is **horizontal only**. The push is about 4 units per tick per
   point of damage, and friction makes the total slide about 5.3 times that. So **an
   explosion slides a player about 21 units per point of damage** (a 125-point rocket:
   about 2600 units). Bullets slide about 10 units per point [D].
6. Monsters, not players, take double damage from a direct RPG hit (`A_CheckEnemySprite`;
   `APLAYER` is not in the enemy list) [S, `src/sector.cpp:2477-2479`, `src/game.cpp:8141-8157`].

Effective health: 100 HP + 100 armor survives about 153 points of damage. 100 armor is
worth about 53 extra HP [D].

### 1.8 Friendly fire, self-damage and frags

- `DEFAULT_DMFLAGS` = friendly fire on, respawn markers on [S, `src/gametypes.h:50`].
- `G_BlockFriendlyFire` blocks damage only when friendly fire is off and the players are
  allies (co-op or the same TDM team). **Self-damage is never blocked** [S, `src/gametypes.h:98-110`, `src/actors.cpp:1707`].
- A suicide adds to `fraggedself`. The frag limit counts frags minus `fraggedself` [S, `src/player.cpp` `P_HandleFragged` ~2555-2716].
- A frozen player is not fragged until shattered (2.4) [S].

### 1.9 Respawn of items and players

- An item respawns when its CON counter reaches `RESPAWNITEMTIME` **768 ticks (25.6 s)**.
  The counter goes up once per tick [C `USER.CON`, S `src/gameexec.cpp` `X_Move`].
  Respawn needs `DMFLAG_RESPAWNITEMS` (weapons, ammo, health) or `DMFLAG_RESPAWNINVENTORY`
  (inventory) [S, `src/gameexec.cpp:3609`]. The `-q` command line sets both and markers [S, `src/cmdline.cpp`].
- **Respawn markers:** red for the first 384 ticks, yellow from 384 to 576, green from 576
  to 768 [S, `src/actors.cpp:4527-4535`].
- **Weapons stay** only in co-op game types (`GAMETYPE_WEAPSTAY`). In Dukematch a weapon
  disappears when taken [S, `src/gameexec.cpp:1375`].
- An item goes to the **closest live player** who is within `RETRIEVEDISTANCE` **844**,
  can see it, and is not shrunk. The item must have existed at least 6 ticks [C, `GAME.CON` pickups, `ifpdistl 844`, `ifcount 6`].
- A player who is full does not take the item: full ammo leaves weapon pickups in place,
  and full inventory items are skipped [S, `src/gameexec.cpp:887-906`; C `ifpinventory`].
- **Player respawn** (`CON_RESETPLAYER`, `src/gameexec.cpp:3268`): 100 HP, armor 0, knee and
  pistol with 48 rounds [S, `src/premap.cpp:744`]. The spawn point is `krand() % numspawns`
  with no safety check, so spawn kills can happen [S, `src/premap.cpp:589`].

### 1.10 Lockstep netcode and random numbers

- NetDuke32 is lockstep. All peers run the same ticks with the same inputs. The bot's
  input is computed inside the tick on every peer [S, `src/game.cpp:9667-9677`].
- `krand()` is a linear congruential generator: `seed * 1664525 + 221297`, returning the
  top 16 bits (0–65535) [S, `build/include/random.h`]. `seed_krand(&seed)` uses a private
  seed. Bot decisions must use `seed_krand(&bot->rand)`; game code (spread, armor, splash)
  uses the global `krand()`.
- **Unlagged:** for a human's hitscan shot, other players are rewound to where that human
  saw them (`Unlag_SetState`, `src/net_tick.cpp:108`). It is skipped for bots and can be
  turned off with `DMFLAG_DISABLEUNLAGGED` [S, `src/net_tick.cpp:108-118`].

---

## 2. Gameplay

### 2.1 Item and map control

- Dukematch is about holding the strong weapons and the atomic health, and denying them.
  Players run a route through the weapon spots and time the respawns [W 1, 2].
- The timing is simple and fixed: 25.6 s after pickup, with a visible marker (1.9). A bot
  that saw the pickup, or sees the marker colour, can know the time fairly.
- High-value items for Dukematch (by effect):

| Item | Effect | Source |
|---|---|---|
| Atomic health | +50 health, up to 200 | [C] `GAME.CON:2230-2243`, `MAXPLAYERATOMICHEALTH 200` |
| Armor (`SHIELD`) | +100 armor, capped at 100 | [C] `SHIELD_AMOUNT 100`; [S] `src/gameexec.cpp:922-926` |
| Large medkit (`SIXPAK`) | +30 health, only below 100 | [C] `GAME.CON:2186-2199` |
| Small medkit (`COLA`) | +10 health, only below 100 | [C] `GAME.CON:2208-2221` |
| Portable medkit (`FIRSTAID`) | Carried. Heals up to 100 from a 100-point store | [C] `FIRSTAID_AMOUNT`; [S] `src/sector.cpp:3135` |
| Steroids | 400 units, about 13.3 s of double acceleration; +25 kick damage; cancels shrinking | [C] `STEROID_AMOUNT 400`; [S] `src/player.cpp:3704`, `src/projectiles.cpp:381-382` |
| Jetpack | 1600 units, drains 1 per tick: about 53 s of flight | [C] `JETPACK_AMOUNT 1600`; [S] `src/player.cpp` ~1693 |
| Holoduke | 2400 units: about 80 s | [C] `HOLODUKE_AMOUNT 2400` |
| Night vision | 1200 units: about 40 s | [C] `HEAT_AMOUNT 1200` |
| Scuba gear | 6400 units: about 213 s underwater | [C] `SCUBA_AMOUNT 6400` |
| Boots | 200 units; protect on damaging floors | [C] `BOOT_AMOUNT 200`; [S] `src/player.cpp:2718` |

- Weapon priorities that players report: devastator and RPG at the top, then the shotgun
  and chaingun. The freezer and shrinker are judged very differently by different players
  ("useless" versus "a kill zone") [W 1, 3].

### 2.2 Movement tactics

- **Circle strafing** and running sideways while shooting are the basic duel moves [W 1].
- **Strafe-running is faster:** forward and sideways input are capped separately, so
  diagonal running is faster than straight [W 4]. The bot's input is also clamped per
  axis (`src/dukebot.cpp:1088-1089`) [S], so the bot gets the same benefit.
- **No rocket jumping** in Duke 3D: explosions push sideways only (1.7) [S]. The push is
  large, so an explosion can throw a player off a ledge or into lava [D].
- **Jetpack:** climbs about 9<<8 z-units per tick [M]. A flying player is hard to hit with
  splash and hard to stomp.
- **Crouching** slows you on the ground (friction 0.69) [S]. It makes you shorter for
  hitscan but slower to dodge.

### 2.3 Explosive traps

- **Pipebombs:** throw several and detonate them together; throw them at choke points, on
  lifts, or through teleporters; crouch to drop one at your feet silently; retreat so a
  chaser walks over it [W 5, 1].
  - Verified detail: crouching drops the bomb with velocity 15. Holding fire throws it
    farther (velocity 140 + 32 per tick held, up to 300). A wall within 512 units in front
    makes the bomb go backward at 1/3 speed [S, `src/player.cpp:1913-1967`].
  - **Anyone can take your pipebomb.** Once it has stopped rolling and 8 ticks have passed,
    the closest player within 788 units who can see it and is not full on bombs picks it up
    (+1 bomb) [S, `src/actors.cpp:5511-5520`].
  - A pipebomb cannot be hit (by gunfire or anything else) while the closest player is within
    1220 units [S, `src/actors.cpp:5328-5331`].
  - Both distances use the game's quick distance, about |dx| + |dy| + |dz|/16
    (`A_FindPlayer`, `A_FP_ManhattanDist` in `src/sector.cpp`) [S].
  - The remote detonates on the next tick after the fire press reaches it; the blast follows
    2 ticks later. About 3–4 ticks from press to blast [D, `src/actors.cpp:5445-5455`].
- **Tripbombs:** hide them around corners, at doorways and at the top or bottom of stairs [W 1].
  - The laser is always visible in Atomic (`TRIPBOMBLASERMODE 0`) [C].
  - It arms after its counter reaches 32. The counter only moves while the nearest player is
    over 768 units away, or once it has passed 16. So placing one and staying close delays
    arming [S, `src/actors.cpp` ~2691-2860].
  - When something changes the beam length, it explodes about 5 ticks later. Shooting it
    sets it off too [S, `src/actors.cpp:2705-2720`].
- **RPG floor splash:** aim at the floor by the target's feet. The blast reaches them
  even if the rocket misses (1.6) [D].

### 2.4 Shrinker, expander and freezer tricks

- **Shrinker → stomp.** A shrunk player is slow, cannot pick up items, and is immune to
  more shrink shots [C `GAME.CON` `ifp pshrunk`; S `src/sector.cpp:2554`]. A full-size enemy
  who comes within 1400 units starts an automatic stomp. If the shrunk player is still within
  1400 after about 16 ticks, they die [S, `src/actors.cpp:2076-2094`, `src/player.cpp:3950-3975`].
  The shrink wears off at `SHRUNKCOUNT` 270 ticks (9 s) and is fully gone at
  `SHRUNKDONECOUNT` 304 [C]. Regrowing under a low ceiling kills [C, `ifgapzl 24`].
- **Steroids cancel the shrink** at once [C, `GAME.CON` `ifp ponsteroids`].
- **The shrink blast** (radius 680, no damage) shrinks every non-owner within 680 units of
  the impact [S, `src/actors.cpp:1175-1178`, `4080`; C `SHRINKERBLASTRADIUS 680`].
- **Expander kills explode.** A player killed by the expander inflates and bursts 32 ticks
  later with a blast of radius 2048 (80–89, 70–79, 60–69) [C, `GAME.CON:3370-3398`, `hitradius 2048 60 70 80 90`].
- **Freezer.** When freeze damage takes a player to 0, they become a frozen statue
  (`pal 1`) instead of dying [C, `GAME.CON` `APLAYER` `ifwasweapon FREEZEBLAST`].
  - Any other hit shatters the statue. The shatterer gets the frag, and an **atomic health**
    drops [C, `GAME.CON:3308-3345`].
  - The closest player who faces the statue within 980 units kicks it automatically
    (`FROZENQUICKKICKDIST 980`, `pkick`) [C].
  - If nobody shatters it, the player thaws after `THAWTIME` 138 ticks (4.6 s) with 1 HP [C].
  - Freeze shots do nothing to a frozen player [S, `src/sector.cpp:2531`].
- **Freezer ricochet:** a freeze shot bounces off walls. `NUMFREEZEBOUNCES` is 3, its damage
  halves on each bounce, and it dies on the third. It can hurt its owner
  (`FREEZERHURTOWNER YES`) [C; S `src/projectiles.cpp:1472-1475`, `G_MoveWeapons`].

### 2.5 Other tricks players use

- Steroids plus night vision; night vision shows players as bright shapes; bubbles give away
  a swimmer [W 5].
- Lead targets with rockets; some players turn autoaim off for full control [W 1].
- Drop a holoduke where an enemy will see it [W 5].

### 2.6 Holoduke

The holoduke is an `APLAYER` sprite in `STAT_PLAYER` with `cstat` 0 [S, `src/actors.cpp` ~1980,
`src/sector.cpp:3094`]. It cannot be hit and autoaim ignores it. A bot that reads the
players' `ps` positions is never fooled by it. A human might be.

### 2.7 What makes a bot fair or a cheat

The bot runs inside the simulation, so it has perfect, zero-delay information:

- It reads every player's exact position and velocity. Humans see the world through their
  network delay and client prediction; NetDuke32 lag-compensates human hitscan against bots
  (1.10), which helps.
- It can know about things behind walls: players, pipebombs, a holoduke's real owner.

Behaviour that reads as **cheating**:
- Tracking or pre-aiming at players through walls.
- Instant 180° turns and perfect aim on first sight.
- Perfect rocket leads at long range.
- Dodging rockets that come from behind.
- Always knowing which pipebombs are live, or where unseen enemies are.

Behaviour that reads as **stupid**:
- Firing the RPG or devastator into a nearby wall.
- Walking into its own pipebomb or tripbomb.
- Standing near a player the expander just killed.
- Freezing someone and walking away without shattering them.
- Shooting a frozen player with the freezer, or a shrunk one with the shrinker.
- Switching weapons mid-duel all the time (each switch costs about 19 ticks).
- Kicking with the foot from far away; running to items it cannot pick up.

Fair limits a bot can keep:
- **Reaction delay** of 5–9 ticks (170–300 ms) after first sight.
- An **aim error** from `seed_krand` that shrinks while it keeps tracking the same target.
- A **turn-rate cap**.
- Only shoot at what `cansee` allows. Remember the last seen position.
- Treat items, pipebombs and markers as known only if seen or heard.
- Give bots the same autoaim as the human default (2, bullets only) so the two sides match.

### 2.8 The classic Dukebot and community bots

**Original 1.3D–1.5 Dukebot** (`computergetinput`, `PLAYER.C`; read in JFDuke3D `player.c:4184`) [O]:

- Used only in fake multiplayer on one machine (`/q# /a`) [W 6].
- Uses `rand()` and `totalclock`, so it is not deterministic and cannot run in a netgame.
- Picks the nearest player; the distance is doubled if not visible.
- Keeps a preferred distance per weapon pair (`fdmatrix`). Our bot still has this table (`src/dukebot.cpp:52`).
- Fires as soon as the target is visible, with no reaction delay.
- Leads by one tick of target movement.
- Dodges rockets, freeze shots, shrink shots and tongues by predicting 8 steps ahead and strafing sideways.
- Skips the RPG if a wall is under 2560 units ahead.
- Kicks when under 256; uses the medkit below 100 HP.
- Strafes with a sine mix. Turns at most 127 angle units per tick and moves `horiz` half the remaining gap each tick.
- Navigates by a breadth-first search over sectors.
- Its weapon timing matches NetDuke32, except the shotgun cycle (28 ticks in 1.5, 30 in NetDuke32) [O/S].

**Others** [W]:

| Bot | Notes | Source |
|---|---|---|
| NetDuke32 "smarter Dukebots" | Work online. This repo's base | [W 7] |
| 20th Anniversary World Tour | Has a bot deathmatch mode | [W 8] |
| EDuke32 old multiplayer bots (2009) | Pistol-heavy | [W 9] |
| DukeThought (Danukem) | CON-based EDuke32 bot, unfinished | [W 10] |
| N64 Duke bots | Called "the stupidest" by players | [W 2] |
| "Santa-bot" (Nuclear Winter mod) | Said to be good | [W 2] |

What players say about Dukebots: they know where every player is, and they are weak at
item control [W 2, 8].

---

## 3. Weapons

### 3.1 Timing rules

- Weapon timing comes from the `weapondefaults` table [S, `src/gamevars.cpp:849-931`] and is run
  by `P_ProcessWeapon` [S, `src/player.cpp:1969-2474`]. The weapon counter (`kickback_pic`)
  goes up once per tick.
- A weapon fires only when it is fully raised (`weapon_pos` 0) [S].
- **A weapon switch takes about 19 ticks** (lower, then raise) [D, `src/player.cpp`, `P_ChangeWeapon` at `src/actors.cpp:294`].
- You cannot switch while the weapon is mid-cycle, reloading, or during a quick kick [S].
- **Quick kick** (its own key) works with any weapon. The kick lands 6 ticks after the press.
  A full kick cycle is 14 ticks [S, `src/sector.cpp:2661`, `src/player.cpp`].

`weapondefaults` [S, `src/gamevars.cpp`, the line is given for each weapon]:

| Weapon | Line | Clip | Reload | FireDelay | TotalTime | HoldDelay | Flags |
|---|---|---|---|---|---|---|---|
| Knee | 849 | 0 | 0 | 7 | 14 | 0 | NOVISIBLE, RANDOMRESTART, AUTOMATIC |
| Pistol | 856 | 12 | 27 | 2 | 5 | 0 | RELOAD_TIMING |
| Shotgun | 863 | 0 | 13 | 4 | 30 | 0 | CHECKATRELOAD; 7 shots per burst |
| Chaingun | 870 | 0 | 0 | 3 | 12 | 3 | AUTOMATIC, FIREEVERYTHIRD, AMMOPERSHOT |
| RPG | 877 | 0 | 0 | 4 | 20 | 0 | — |
| Pipebomb | 884 | 0 | 30 | 6 | 19 | 12 | THROWIT |
| Shrinker | 891 | 0 | 0 | 10 | 12 | 0 | GLOWS |
| Devastator | 898 | 0 | 0 | 3 | 6 | 5 | FIREEVERYOTHER, AMMOPERSHOT; 2 per burst |
| Tripbomb | 905 | 0 | 16 | 3 | 16 | 7 | NOVISIBLE, STANDSTILL, CHECKATRELOAD |
| Freezer | 912 | 0 | 0 | 3 | 5 | 0 | RESET |
| Detonator | 919 | 0 | 10 | 2 | 10 | 0 | — |
| Expander | 926 | 0 | 0 | 3 | 5 | 0 | — |

### 3.2 Summary table

Damage is per hit on a player, before armor. Direct hits lose 1 point (1.7). "Period" is
the time between shots while fire is held.

| # | Weapon | Kind | Damage | Period (ticks) | Projectile speed | Splash radius | Spread | Weapon pickup / ammo pickup / max |
|---|---|---|---|---|---|---|---|---|
| 1 | Mighty Foot | melee hitscan | 10–17; +25 on steroids | 10–13 | — | — | — | — |
| 2 | Pistol | hitscan | 6–11 | 5; 27-tick reload every 12 shots | — | — | none on target, else ±16 | 48 / 12 (48 for the big box) / 200 |
| 3 | Shotgun | hitscan, 7 pellets | 10–15 per pellet (70–105) | 30 | — | — | ±16 always | 10 / 10 / 50 |
| 4 | Chaingun | hitscan | 9–14 | 3 | — | — | ±16 always | 50 / 50 / 200 |
| 5 | RPG | rocket | 105–146 on a hit, splash bands below | 20 | 322 | 1780 | none | 5 / 5 / 50 |
| 6 | Pipebomb | thrown, remote | 35–139 splash | throw about 11, then detonate | 70–150 at release | 2500 | — | 5 per box / — / 50 |
| 7 | Shrinker | projectile | 0; shrinks | 12 | 384 | 680 (shrink only) | none | 10 / 5 / 50 |
| 7b | Expander | hitscan | 15 | 5 | — | — | as the pistol | with the shrinker / 20 / 50 |
| 8 | Devastator | 2 small rockets | about 27–38 each | 2 rockets per 6 | 322 | 890 | ±16 angle, ±256 `zvel` | 15 / 15 / 99 |
| 9 | Tripbomb | wall mine | 25–99 splash | 16 | — | 3880 | — | 1 / — / 10 |
| 10 | Freezer | bouncing projectile | 20–27, halved per bounce | 4 | 322 | — | none | 25 / 25 / 99 |

Sources for the table:
- Strengths: [C] `USER.CON` `KNEE_WEAPON_STRENGTH 10`, `PISTOL_WEAPON_STRENGTH 6`, `SHOTGUN_WEAPON_STRENGTH 10`, `CHAINGUN_WEAPON_STRENGTH 9`, `RPG_WEAPON_STRENGTH 140`, `HANDBOMB_WEAPON_STRENGTH 140`, `SHRINKER_WEAPON_STRENGTH 0`, `GROWSPARK_WEAPON_STRENGTH 15`, `FREEZETHROWER_WEAPON_STRENGTH 20`, `TRIPBOMB_STRENGTH 100`.
- Radii: [C] `RPGBLASTRADIUS 1780`, `PIPEBOMBRADIUS 2500`, `SHRINKERBLASTRADIUS 680`, `TRIPBOMBBLASTRADIUS 3880`.
- Max ammo: [C] `MAXPISTOLAMMO 200`, `MAXSHOTGUNAMMO 50`, `MAXCHAINGUNAMMO 200`, `MAXRPGAMMO 50`, `MAXHANDBOMBAMMO 50`, `MAXSHRINKERAMMO 50`, `MAXGROWAMMO 50`, `MAXDEVISTATORAMMO 99`, `MAXFREEZEAMMO 99`, `MAXTRIPBOMBAMMO 10`.
- Pickups: [C] `GAME.CON:1908-2411` (`addweapon` and `addammo` in each pickup actor).
- Randomness, speeds, periods: [S] and [D] as given in 3.3.

### 3.3 Weapon notes

**Mighty Foot (knee).**
- Damage 10 + `krand() & 7`, plus 25 on steroids [S, `src/projectiles.cpp:362-382`].
- Short reach: the hit point must be within |dx| + |dy| < 1024 of the player [S, `src/projectiles.cpp:1239`].
- Kicking with the foot selected slows you (friction 0.69 while the counter is over 10) [S, `src/player.cpp:3710`].
- DM use: finishing frozen players. The quick kick is a free extra hit at close range.

**Pistol.**
- Bullet damage 6 + `krand()%6` [S/C].
- One shot every 5 ticks (6 per second). After every 12th round there is a 27-tick reload. That is 12 shots per 82 ticks, about 37 damage per second sustained [D].
- Exact when the crosshair is on the target (1.3).
- You start with 48 rounds [S, `src/premap.cpp:744`].
- DM use: the starting and long-range weapon.

**Shotgun.**
- 7 pellets of 10–15 each [S/C]. One shot per 30 ticks: 70–105 per shot, up to about 88 damage per second [D].
- The first shot comes 3 ticks after pressing fire [D].
- Every pellet gets spread, even with autoaim [S].
- The weapon pickup gives 10 shells. Shotguns dropped by Pig Cops give 0 plus 1–4 shells (only with monsters on) [C, `GAME.CON:2145-2173`].
- Web sources say 10 per pellet; the source adds `krand()%6` (see the disagreement table).
- DM use: the best close and mid-range hitscan weapon.

**Chaingun (Ripper).**
- 9–14 per bullet, one bullet every 3 ticks (10 per second), about 115 damage per second if all hit [S/C/D].
- Always spread. Up to about 3000 units every bullet hits a perfectly centred target [D].
- DM use: steady damage at any range. Ammo-hungry: 50 per pickup lasts 5 s of fire.

**RPG.**
- Rocket strength 140 + `krand() & 7` (140–147) [S, `src/projectiles.cpp:1467`; C].
- On impact: blast radius 1780 with x = strength [S, `src/actors.cpp:4068`].
- Bands [D]:

| Distance from impact | Damage |
|---|---|
| under 593 | 105–146 |
| 593 to 1186 | 70–109 |
| 1187 to 1779 | 35–72 |

- One shot per 20 ticks (1.5 per second). The first leaves 3 ticks after the press [D].
- Speed 322 per tick, no spread, no gravity [S].
- Rockets start about 36 units from the player's centre, ahead and to one side (angle + 348) [S, `src/projectiles.cpp:1462-1464`].
- DM use: the main power weapon. Aim at the floor or a wall next to a moving target.
- **Never fire it at a wall or player within 1780 units.**

**Pipebomb.**
- Strength 140; radius 2500 [C]. Bands: 105–139 under 833, 70–104 under 1667, 35–69 under 2500 [D].
- Throw: hold fire to throw farther (2.3). The throw happens at weapon counter 12, about 11 ticks after the press unless fire is held. The game then switches to the detonator [S/D].
- Each pipebomb box gives 5 bombs and the weapon [C, `GAME.CON:2096-2110`, `HANDBOMBBOX 5`].
- Bombs placed in the map respawn [S].
- DM use: traps, area denial, and finishing a target around a corner.

**Shrinker.**
- Shrink shot: speed 384, `clipdist` 32, no damage [S/C].
- One shot per 12 ticks; the first leaves 9 ticks after the press [D].
- Effects: see 2.4.
- The weapon pickup gives 10 crystals and also gives the expander [C, `GAME.CON:2365`; S `src/actors.cpp:264-266`]. Each crystal pickup gives 5 [C `CRYSTALAMMOAMOUNT`].
- Web sources give a max of 30; the CON says 50.
- DM use: shrink, then walk close for the automatic stomp. Useless against steroid users.

**Expander.**
- Hitscan, 15 per hit, exact like the pistol [C/S].
- One shot per 5 ticks: up to 90 damage per second [D].
- Ammo 20 per pickup, max 50 [C `GROWCRYSTALAMMOAMOUNT`, `MAXGROWAMMO`]. Select it by pressing the shrinker key again.
- DM use: strong mid-range hitscan. A kill makes the victim explode (2048 radius) a second later. Back off.

**Devastator.**
- Fires 2 small rockets per 6 ticks (10 per second), alternating sides [S/D].
- Each rocket: strength (140–147) >> 2 = 35–36. Blast radius 890 with x = 35–39 [S, `src/projectiles.cpp:1514`, `src/actors.cpp:4071-4073`].
- Bands about 27–38, 17–29 and 8–18 [D].
- Spread: angle ±16, `zvel` ±256 per rocket [S, `src/projectiles.cpp:1515-1516`].
- If every rocket lands in the core, that is over 300 damage per second [D].
- 15 rockets per pickup lasts 1.5 s of fire.
- Web sources give 50 per shot and +25 ammo; the CON and source say 35–36 per rocket and +15.
- DM use: devastating at close-mid range, but it hurts you within 890 of the impact.

**Laser tripbomb.**
- Strength 100; radius 3880 [C]. Bands: 75–99 under 1293, 50–74 under 2587, 25–49 under 3880 [D].
- Placed on a wall within 290 units ahead, and not within 290 of another tripbomb [S, `src/player.cpp:2176-2183`].
- Each pickup gives 1; max 10 [C].
- Arming and triggering: see 2.3.
- DM use: traps on routes. Its blast radius is huge, so stay far away.

**Freezer.**
- Freeze shot strength 20 + `krand() & 7` (20–27) [S/C].
- Speed 322; half the normal size; `zvel` nudged by −32 (slightly upward) [S, `src/projectiles.cpp:1472-1475`].
- One shot per 4 ticks: 7.5 per second, up to about 175 damage per second [D].
- Bounces and halves (2.4). Can hurt its owner [C].
- Freeze shots skip frozen players [S].
- DM use: very strong close-range damage. A kill needs a follow-up hit (2.4).

### 3.4 Health and armor

| Value | Number | Source |
|---|---|---|
| Starting and normal max health | 100 | [C] `MAXPLAYERHEALTH 100` |
| Max health with atomic health | 200 | [C] `MAXPLAYERATOMICHEALTH 200` |
| Max armor | 100: `gamestartup` passes `MAXPLAYERHEALTH` as both max health and max armor. The CON comment on `MAXPLAYERATOMICHEALTH` ("doubles as maxarmor") is wrong for this code | [C] `USER.CON:112`; [S] `src/gamedef.cpp:5326` |
| Starting armor | 0 | [C] `STARTARMORHEALTH 0`; [S] `src/gameexec.cpp:3268` |
| Armor absorbs | 20–49% of each hit | [S] `src/player.cpp:172` |
| Water fountain heals to | 50 | [C] `MAXWATERFOUNTAINHEALTH 50` |
| Fall damage | 13 at 256<<8 z-units of fall, 45 at 1024<<8 | [M] design doc |

Pickups are listed in 2.1.

### 3.5 Web vs source disagreements

| Claim | Web, or the original 1.5 code | NetDuke32 source / CON (preferred) |
|---|---|---|
| RPG direct hit | 240 direct, 120 splash [W 3] | 105–146 on players; doubling applies to monsters only [S `src/sector.cpp:2477-2479`] |
| Shrinker max ammo | 30 [W 3] | 50 [C `MAXSHRINKERAMMO`] |
| Devastator damage | 50 per shot [W 3] | 35–36 per rocket, 2 rockets [S/C] |
| Devastator ammo pickup | 25 [W 3] | 15 [C `DEVISTATORAMMOAMOUNT`]; dnr.duke4.net also says 15 [W 11] |
| Freezer bounces | Up to 2 [W 3] | `NUMFREEZEBOUNCES 3`, but the shot dies on the third, so 2 bounces carry on [C/S] |
| Shotgun pellet damage | 10 [W 3, 11] | 10–15 (`+ krand()%6`) [S `src/projectiles.cpp:1269`] |
| Tripbomb arming | About two seconds [W 3] | At least 32 ticks (1.1 s), paused while a player is within 768 [S] |
| Shotgun cycle | 28 ticks in the 1.5 code [O] | 30 ticks in NetDuke32 [S] |
| Pistol accuracy | Original 1.5: spread whenever autoaim finds no target [O] | NetDuke32: exact when the crosshair trace hits a player, even with autoaim off [S `src/projectiles.cpp:582-603`] |

---

## 4. What this means for the bot

In priority order.

### 4.1 Aim and leading

- **Hitscan weapons** (no lead needed): pistol, shotgun, chaingun, expander, and the knee or
  quick kick at close range.
- **Projectiles** (lead needed): RPG, devastator and freezer at 322 units per tick; shrinker at 384.
  Lead time in ticks = distance / speed. Aim at target position + target velocity × lead
  time. Repeat once with the new distance. Use integer math only. A running target
  (194 per tick) crossing at 3000 units moves about 1800 units while the rocket flies.
- Use `horiz = 100 − 8 · dz / dist` for pitch (1.4).
- Projectiles hit a player inside ±264 units; hitscan inside about ±148. With autoaim off
  the bot gets no proximity fuse on rockets.
- **Prefer splash over direct hits with rockets** at range: aim at the floor by the
  target's feet or the wall behind them.
- With `auto_aim` 0 the pistol and expander are exact when the crosshair trace hits.
  A bot with perfect aim would never miss with them, so **its aim error must come from the
  bot**, not from the game.

### 4.2 Splash safety (distance from the impact point to the bot)

| Weapon | No damage beyond | Heavy damage inside |
|---|---|---|
| RPG | 1780 | 593 (105–146) |
| Devastator rocket | 890 | 297 (27–38 per rocket) |
| Pipebomb | 2500 | 833 (105–139) |
| Tripbomb | 3880 | 1293 (75–99) |
| Expander kill (32 ticks after death) | 2048 | 683 (80–89) |
| Shrinker blast | 680 | shrinks, no damage; does not affect the owner |

- Check the impact point along the aim line (hitscan to the first wall or target), not just
  the target's distance. The current bot does this for the RPG with radius + 512 (`src/dukebot.cpp:640`).
- Remember the knockback: a close blast can throw the bot (or the target) about 21 units per
  point of damage. Avoid fighting with explosives next to lava or pits.

### 4.3 Weapon choice by range

| Range | First choice | Also good | Avoid |
|---|---|---|---|
| Under 900 | Shotgun, freezer, chaingun | Quick kick on top of any weapon | RPG, devastator, pipebomb (self-damage) |
| 900–1800 | Shotgun, chaingun, devastator, expander | Freezer | RPG (self-splash) |
| 1800–4000 | RPG (floor or wall splash), chaingun | Expander, devastator | Freezer (easy to dodge) |
| Over 4000 | Chaingun, pistol, expander | RPG on slow or still targets | Shotgun (pellets spread out) |

- Frozen target: any non-freeze hit, or the quick kick (automatic within 980 if facing).
  Never the freezer.
- Shrunk target: walk within 1400 for the automatic stomp. Never the shrinker.
- Target on steroids: no shrinker.
- Do not switch weapons in a duel unless the gain is large: a switch costs about 19 ticks.
- Respect the pistol reload (27 ticks after every 12th round) and the shotgun's 30-tick cycle.

### 4.4 Items and timing

- Respawn is 768 ticks after pickup. Markers show red (0–384), yellow (384–576) and green
  (576–768). The bot already reads markers (`DukeBot_ItemRespawnTicks`, `src/dukebot.cpp:303`).
- The bot cannot take an item it is full on. Don't route to them.
- The closest player within 844 who can see the item gets it.
- Atomic health (+50 to 200) and armor (+100) are the top items. Armor is worth about 53 HP.
- Enemy pipebombs at rest can be picked up within 788 units.

### 4.5 Fairness and looking human

- Add a reaction delay of 5–9 ticks on first sight (the current bot uses 4–10, `src/dukebot.h:13-14`).
- Add an aim error from `seed_krand` that shrinks while tracking.
- Cap the turn rate (the original Dukebot used 127 angle units per tick).
- **Fire only when roughly on target.** The current bot fires when `|angleDelta| < 1024`,
  which is almost always (the delta range is ±1024) (`src/dukebot.cpp:634`).
- Use only what is visible (`cansee`), heard, or remembered. No wall-hacks.
- Consider giving bots `auto_aim 2` so they match the human default.

### 4.6 Determinism (from CLAUDE.md, still true for combat)

- Integer math only; random numbers only from `seed_krand(&bot->rand)`.
- Read only synchronized state. Do not read `ud.config.AutoAim` (per client); read the synced `ps->auto_aim`.
- Projectile prediction and splash checks must iterate sprites in a fixed order (by stat list and index).

---

## Sources

Source code and data (all [S]/[C] marks):
- NetDuke32 source in this repo, `source/netduke32/src/` and `source/build/`.
- The CON files (`USER.CON`, `GAME.CON`, `DEFS.CON`) inside the user's Atomic `DUKE3D.GRP`, extracted outside the repo.
- The original 1.5 player code as kept in JFDuke3D: `https://raw.githubusercontent.com/jonof/jfduke3d/master/src/player.c` (and `actors.c`, `sector.c`, `game.c`).

Web ([W] marks):
1. Duke4.net, "Duke Nukem 3D online tips": https://forums.duke4.net/topic/3976-duke-nukem-3d-online-tips/page__p__87244
2. Duke4.net, "Are there any good bots for DN3D": https://forums.duke4.net/topic/10432-are-there-any-good-bots-for-dn3d-and-the-fan-made-mp-maps/
3. Ludo.guide weapon pages, for example https://ludo.guide/guide/duke-nukem-3d/03-03-05-rocket-propelled-grenade-rpg-projectile-e (also `03-03-03` shotgun, `03-03-04` chaingun, `03-03-06` pipebomb, `03-03-07` shrinker, `03-03-08` devastator, `03-03-09` tripbomb, `03-03-10` freezer, `03-03-11` expander)
4. Speed Demos Archive, "Game Mechanics and Glitches": https://kb.speeddemosarchive.com/Duke_Nukem_3D/Game_Mechanics_and_Glitches
5. DUKEWALK.TXT (1996 tips file): https://bbsfiles1.retropc.se/524/DUKEWALK.TXT
6. Ludo.guide, setting up a game with bots: https://www.ludo.guide/guide/duke-nukem-3d/08-13-how-do-you-set-up-a-multiplayer-game-with-bo
7. EDuke32 wiki, NetDuke32: https://wiki.eduke32.com/wiki/NetDuke32
8. Duke4.net bots thread: https://forums.duke4.net/topic/8648-dubebots/page__view__findpost__p__246200
9. Duke4.net, EDuke32 old multiplayer: https://forums.duke4.net/topic/6523-eduke32-oldmp/page__st__180
10. Duke4.net, DukeThought: https://forums.duke4.net/topic/9586-dukethought/
11. Duke Nukem Repository weapon list: https://dnr.duke4.net/d3d-weaponry.php.html

Not reachable from this session: `forums.3drealms.com` (not in the allowed network
hosts), `web.archive.org`, and `dukenukem.fandom.com` (HTTP 402).
