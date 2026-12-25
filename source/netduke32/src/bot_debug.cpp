//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

#include "duke3d.h"
#include "osd.h"
#include "timer.h"
#include "bot_debug.h"
#include "bot_sim.h"
#include "bot_nav.h"

int32_t bot_debug;
int32_t bot_turbo;

// ---- Per-bot metrics ------------------------------------------------------

// What a bot was doing in a stuck second (BotDebug_StuckWhy). Only the last
// three are dumb moments; the others are stops a player makes too (nocall: combat
// steered, so it depends on the fight).
enum
{
    STUCKBY_FIGHT,   // An enemy in sight for a quarter of the second or more.
    STUCKBY_LIFT,    // Calling, waiting for or riding a lift.
    STUCKBY_DOOR,    // At a switch to open a door, or keeping clear of a turning swing door.
    STUCKBY_BLAST,   // Blowing a breakable wall open, or shooting a fan.
    STUCKBY_WAIT,    // On a taken item's spot, waiting for it to come back.
    STUCKBY_TURN,    // Reached its goal or took an item and turned round: plenty of ground covered, back where the second began.
    STUCKBY_NOCALL,  // The path follower did not run: combat moved the bot.
    STUCKBY_NOPLAN,  // No path to follow (idle, or between goals).
    STUCKBY_NOWAY,   // The last plan found no way to its goal.
    STUCKBY_PATH,    // Following a path and not getting anywhere.
    STUCKBY_NUM
};
static char const *const stuckByName[STUCKBY_NUM] = { "fight", "lift", "door", "blast", "wait", "turn", "nocall", "noplan", "noway", "path" };

typedef struct
{
    int64_t  distance;  // XY units travelled while alive (teleports excluded).
    int32_t  aliveTicks;
    int32_t  stuckSeconds;  // 1-second windows with < 256 units of progress.
    int32_t  stuckBy[STUCKBY_NUM];  // The same, by what the bot was doing.
    int32_t  windowSee;             // botAI statSeeTicks when the window began.
    int32_t  deaths;
    int32_t  fallDeaths;
    uint64_t thinkTicks;  // Performance-counter ticks spent in DukeBot_GetInput.
    int32_t  thinkCalls;
    vec3_t   lastPos;
    vec3_t   windowPos;
    int32_t  windowTicks;
    int32_t  windowDist;     // Ground covered in the window (a turn round covers plenty and ends where it began).
    int32_t  prevGets;       // Goals reached plus items picked up, as of the last tick.
    int32_t  lastGetTick;    // The tick that sum last rose (0: never).
    int32_t  strandedTicks;  // Alive with no way on foot back to the main graph component.
    int32_t  strandTick;     // The last tick counted as stranded.
    // Combat (A_IncurDamage hook and ammo deltas).
    int32_t  dmgDealt, dmgTaken, dmgSelf, hitsDealt;
    int32_t  dmgByWeapon[MAX_WEAPONS];  // Dealt to other players, by the weapon that did it.
    int32_t  ammoSpent[MAX_WEAPONS];
    int16_t  prevAmmo[MAX_WEAPONS];
    // Weapons held (alive ticks, and ticks with an enemy in sight, by the
    // weapon in hand) and how soon after spawning a bot has a real gun: a
    // shotgun, chaingun, RPG, devastator, freezer or expander with ammo (the
    // fighting guns; not bombs, mines or the shrinker).
    int32_t  heldW[MAX_WEAPONS], seeW[MAX_WEAPONS];
    int32_t  prevSee;
    int32_t  lifeTicks;   // Alive ticks in this life so far.
    int32_t  lives;       // Lives begun.
    int32_t  gunLives;    // Lives in which a real gun was had.
    int64_t  gunDelay;    // Their ticks from spawn to the first one.
    int32_t  gunTicks;    // Alive ticks with a real gun.
    int32_t  gunHeld;     // Of those, ticks with one in hand.
    uint8_t  hadGun;      // This life.
    uint8_t  wasDead;
} BotMetrics_t;

static BotMetrics_t botMetrics[MAXPLAYERS];

// ---- Exploration coverage (observation only) --------------------------------
// Explorable = nav nodes reachable on foot from a spawn point that also lead
// back to one (no jetpack flights; no one-way pits). Each node stands for the floor area of its sampling cell. A bot
// "sees" a node when it passes within the node's cell. Reported: how much of
// the explorable area the bots covered and how fast.

static uint8_t  *exploreReach;            // Per node: explorable.
static uint8_t  *exploreJet;              // Per node: reachable from a spawn when jetpack flights count.
static uint16_t *exploreSeen;             // Per node: bit per player who has been there.
static int32_t   exploreNodes;            // numNodes the arrays were made for.
static int64_t   exploreArea, exploreSeenArea, exploreBotArea[MAXPLAYERS];
static int64_t   exploreLockedArea;    // Reachable on foot only through locks nothing known opens.
static int16_t   exploreLockDoors[8];  // Those locks (sectors), on the edge of the explorable part.
static int32_t   exploreNumLockDoors;
static int32_t   exploreT[3];             // Ticks to 50 / 75 / 90 % (-1: not reached).
static int32_t   exploreAt[3];            // Coverage (per mille) at 60 / 120 / 180 s.
static uint32_t  exploreGen;
static int64_t  *exploreSectArea;          // Per sector: explorable area in it.
static uint16_t *exploreSectSeen;          // Per sector: bit per player who has been in it.
static int64_t   exploreSectSeenArea, exploreSectBotArea[MAXPLAYERS];

static inline int64_t Explore_NodeArea(NavNode_t const *n)
{
    int64_t const s = max<int32_t>(n->spacing, 64);
    return (s * s) >> 12;  // 64x64 units = 1.
}

static void Explore_Reset(void)
{
    DO_FREE_AND_NULL(exploreReach);
    DO_FREE_AND_NULL(exploreJet);
    DO_FREE_AND_NULL(exploreSeen);
    DO_FREE_AND_NULL(exploreSectArea);
    DO_FREE_AND_NULL(exploreSectSeen);
    exploreSectSeenArea = 0;
    Bmemset(exploreSectBotArea, 0, sizeof(exploreSectBotArea));
    exploreNodes = 0;
    exploreArea = exploreSeenArea = 0;
    exploreLockedArea = 0, exploreNumLockDoors = 0;
    Bmemset(exploreBotArea, 0, sizeof(exploreBotArea));
    for (int k = 0; k < 3; k++) exploreT[k] = -1, exploreAt[k] = -1;

    if (!g_nav.built || g_nav.numNodes <= 0)
        return;

    int32_t const n = g_nav.numNodes;
    exploreNodes    = n;
    exploreGen      = g_nav.generation;
    exploreReach    = (uint8_t *)Xcalloc(n, 1);
    exploreSeen     = (uint16_t *)Xcalloc(n, sizeof(uint16_t));

    // On foot, as the bots' own graph sees it (Nav_ComputeTraps): no
    // flights, and no locks nothing known opens. A door only a script or a
    // monster's death opens (E2L3 195 and 199: activators with no switch)
    // shuts off what lies behind it in a match without monsters. What such
    // locks shut off is reported apart (exploreLocked), so a lock the nav
    // wrongly thinks nothing opens shows up instead of vanishing.
    auto lockedShut = [](NavLink_t const *l)
    {
        return (l->flags & NLF_LOCKED) && BotNav_UnlockSwitch(l->sect) < 0
               && !(g_nav.sectFrame && (unsigned)l->sect < (unsigned)numsectors && g_nav.sectFrame[l->sect] >= 0);
    };

    int32_t *seedNodes = (int32_t *)Xmalloc(max((int32_t)g_numPlayerSprites, 1) * sizeof(int32_t));
    int32_t  seeds     = 0;
    for (int32_t i = 0; i < g_numPlayerSprites; i++)
    {
        vec3_t        pos  = g_playerSpawnPoints[i].pos;
        int32_t const node = BotNav_NearestNode(&pos, g_playerSpawnPoints[i].sectnum, 512);
        bool          dup  = node < 0;
        for (int32_t k = 0; k < seeds && !dup; k++) dup = seedNodes[k] == node;
        if (!dup)
            seedNodes[seeds++] = node;
    }

    // Nodes reachable from a spawn over the links use() accepts, and back to
    // one: a pit you can drop into but never leave (without dying) is a
    // trap, not part of the map to explore.
    auto reachable = [&](uint8_t *out, auto use)
    {
        int32_t *q = (int32_t *)Xmalloc(n * sizeof(int32_t));
        int32_t  h = 0, t = 0;
        for (int32_t i = 0; i < seeds; i++)
            if (!out[seedNodes[i]])
                out[seedNodes[i]] = 1, q[t++] = seedNodes[i];
        while (h < t)
        {
            auto const nd = &g_nav.nodes[q[h++]];
            for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
                if (use(&g_nav.links[l]) && !out[g_nav.links[l].to])
                    out[g_nav.links[l].to] = 1, q[t++] = g_nav.links[l].to;
        }
        // Backward search from the spawn nodes over reversed links.
        int32_t *revStart = (int32_t *)Xcalloc(n + 1, sizeof(int32_t));
        for (int32_t a = 0; a < n; a++)
            for (int32_t l = g_nav.nodes[a].firstLink, le = l + g_nav.nodes[a].numLinks; l < le; l++)
                if (use(&g_nav.links[l]))
                    revStart[g_nav.links[l].to + 1]++;
        for (int32_t i = 0; i < n; i++) revStart[i + 1] += revStart[i];
        int32_t *revFrom = (int32_t *)Xmalloc(max(revStart[n], 1) * sizeof(int32_t));
        int32_t *fill    = (int32_t *)Xmalloc(n * sizeof(int32_t));
        Bmemcpy(fill, revStart, n * sizeof(int32_t));
        for (int32_t a = 0; a < n; a++)
            for (int32_t l = g_nav.nodes[a].firstLink, le = l + g_nav.nodes[a].numLinks; l < le; l++)
                if (use(&g_nav.links[l]))
                    revFrom[fill[g_nav.links[l].to]++] = a;
        uint8_t *back = (uint8_t *)Xcalloc(n, 1);
        h = t = 0;
        for (int32_t i = 0; i < seeds; i++)
            if (!back[seedNodes[i]])
                back[seedNodes[i]] = 1, fill[t++] = seedNodes[i];
        while (h < t)
        {
            int32_t const b = fill[h++];
            for (int32_t r = revStart[b]; r < revStart[b + 1]; r++)
                if (!back[revFrom[r]])
                    back[revFrom[r]] = 1, fill[t++] = revFrom[r];
        }
        for (int32_t i = 0; i < n; i++) out[i] &= back[i];
        Xfree(back);
        Xfree(fill);
        Xfree(revFrom);
        Xfree(revStart);
        Xfree(q);
    };

    // With jetpack flights (any fuel): which nodes can be reached at all.
    exploreJet = (uint8_t *)Xcalloc(n, 1);
    {
        int32_t *q = (int32_t *)Xmalloc(n * sizeof(int32_t));
        int32_t  h = 0, t = 0;
        for (int32_t i = 0; i < seeds; i++)
            if (!exploreJet[seedNodes[i]])
                exploreJet[seedNodes[i]] = 1, q[t++] = seedNodes[i];
        while (h < t)
        {
            auto const nd = &g_nav.nodes[q[h++]];
            for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
                if (!exploreJet[g_nav.links[l].to])
                    exploreJet[g_nav.links[l].to] = 1, q[t++] = g_nav.links[l].to;
        }
        Xfree(q);
    }

    reachable(exploreReach,
              [&](NavLink_t const *l)
              {
                  return l->type != NL_JETPACK && !lockedShut(l);
              });

    // Behind locks nothing known opens: the area, and the locks on its edge.
    {
        uint8_t *loose = (uint8_t *)Xcalloc(n, 1);
        reachable(loose,
                  [](NavLink_t const *l)
                  {
                      return l->type != NL_JETPACK;
                  });
        exploreLockedArea   = 0;
        exploreNumLockDoors = 0;
        for (int32_t i = 0; i < n; i++)
        {
            if (loose[i] && !exploreReach[i])
                exploreLockedArea += Explore_NodeArea(&g_nav.nodes[i]);
            if (!exploreReach[i])
                continue;
            auto const nd = &g_nav.nodes[i];
            for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
            {
                auto const link = &g_nav.links[l];
                if (!loose[link->to] || exploreReach[link->to] || !lockedShut(link))
                    continue;
                bool known = false;
                for (int32_t k = 0; k < exploreNumLockDoors && !known; k++) known = exploreLockDoors[k] == link->sect;
                if (!known && exploreNumLockDoors < 8)
                    exploreLockDoors[exploreNumLockDoors++] = link->sect;
            }
        }
        Xfree(loose);
    }
    Xfree(seedNodes);

    exploreSectArea = (int64_t *)Xcalloc(numsectors, sizeof(int64_t));
    exploreSectSeen = (uint16_t *)Xcalloc(numsectors, sizeof(uint16_t));
    for (int32_t i = 0; i < n; i++)
        if (exploreReach[i])
        {
            int64_t const a = Explore_NodeArea(&g_nav.nodes[i]);
            exploreArea += a;
            exploreSectArea[g_nav.nodes[i].sect] += a;
        }
}

static void Explore_Visit(int playerNum)
{
    auto const p = g_player[playerNum].ps;
    if (!exploreSeen || exploreGen != g_nav.generation || p->cursectnum < 0 || playerNum >= 16)
        return;

    uint16_t const bit  = (uint16_t)(1u << playerNum);
    int32_t const  feet = p->on_ground ? (int32_t)actor[p->i].floorz : p->pos.z + NAV_EYE_STAND;
    int16_t const  s    = p->cursectnum;

    // Rooms entered.
    if (exploreSectArea[s] && !(exploreSectSeen[s] & bit))
    {
        if (!exploreSectSeen[s])
            exploreSectSeenArea += exploreSectArea[s];
        exploreSectSeen[s] |= bit;
        exploreSectBotArea[playerNum] += exploreSectArea[s];
    }

    for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++)
    {
        if (!exploreReach[i] || (exploreSeen[i] & bit))
            continue;
        auto const    n = &g_nav.nodes[i];
        int32_t const r = max<int32_t>(n->spacing, 96);
        if (klabs(n->pos.x - p->pos.x) > r || klabs(n->pos.y - p->pos.y) > r || klabs(n->pos.z - feet) > (64 << 8))
            continue;
        int64_t const a = Explore_NodeArea(n);
        if (!exploreSeen[i])
            exploreSeenArea += a;
        exploreSeen[i] |= bit;
        exploreBotArea[playerNum] += a;
    }
}

static void Explore_Tick(int32_t elapsed)
{
    if (!exploreArea)
        return;
    int32_t const pm = (int32_t)(exploreSeenArea * 1000 / exploreArea);
    static int32_t const thresholds[3] = { 500, 750, 900 };
    for (int k = 0; k < 3; k++)
        if (exploreT[k] < 0 && pm >= thresholds[k])
            exploreT[k] = elapsed;
    for (int k = 0; k < 3; k++)
        if (elapsed == (k + 1) * 60 * REALGAMETICSPERSEC)
            exploreAt[k] = pm;
}

static void Explore_WriteJSON(FILE *f)
{
    int32_t bots = 0;
    int64_t sum = 0, sumSect = 0;
    for (int ALL_PLAYERS(i))
        if (g_player[i].isBot)
            bots++, sum += exploreBotArea[i], sumSect += exploreSectBotArea[i];
    fprintf(f, "  \"exploreRooms\": {\"coverage\": %.1f, \"perBot\": %.1f, \"unseen\": [", exploreArea ? 100.0 * exploreSectSeenArea / exploreArea : 0.0,
            (exploreArea && bots) ? 100.0 * sumSect / bots / exploreArea : 0.0);
    // The largest rooms nobody went into: [sector, % of the explorable area].
    int32_t shown[8], numShown = 0;
    for (; exploreSectArea && exploreArea && numShown < 8; numShown++)
    {
        int32_t best = -1;
        for (int32_t s = 0; s < numsectors; s++)
        {
            bool taken = false;
            for (int32_t k = 0; k < numShown; k++) taken |= shown[k] == s;
            if (!taken && !exploreSectSeen[s] && exploreSectArea[s] > 0 && (best < 0 || exploreSectArea[s] > exploreSectArea[best]))
                best = s;
        }
        if (best < 0)
            break;
        shown[numShown] = best;
        fprintf(f, "%s[%d, %.1f]", numShown ? ", " : "", best, 100.0 * exploreSectArea[best] / exploreArea);
    }
    fprintf(f, "]},\n");

    // Shut off by locks nothing known opens (not counted in the area above).
    fprintf(f, "  \"exploreLocked\": {\"area\": %" PRId64 ", \"pct\": %.1f, \"doors\": [", exploreLockedArea,
            (exploreArea + exploreLockedArea) ? 100.0 * exploreLockedArea / (exploreArea + exploreLockedArea) : 0.0);
    for (int32_t k = 0; k < exploreNumLockDoors; k++) fprintf(f, "%s%d", k ? ", " : "", exploreLockDoors[k]);
    fprintf(f, "]},\n");

    fprintf(f, "  \"explore\": {\"area\": %" PRId64 ", \"coverage\": %.1f, \"perBot\": %.1f, \"t50\": %d, \"t75\": %d, \"t90\": %d, \"at60\": %.1f, \"at120\": %.1f, \"at180\": %.1f",
            exploreArea, exploreArea ? 100.0 * exploreSeenArea / exploreArea : 0.0, (exploreArea && bots) ? 100.0 * sum / bots / exploreArea : 0.0,
            exploreT[0] >= 0 ? exploreT[0] / REALGAMETICSPERSEC : -1, exploreT[1] >= 0 ? exploreT[1] / REALGAMETICSPERSEC : -1,
            exploreT[2] >= 0 ? exploreT[2] / REALGAMETICSPERSEC : -1, exploreAt[0] / 10.0, exploreAt[1] / 10.0, exploreAt[2] / 10.0);

    // The biggest explorable sectors nobody reached (where to look for nav gaps).
    fprintf(f, ", \"unseen\": [");
    if (exploreSeen && exploreGen == g_nav.generation)
    {
        int64_t *area = (int64_t *)Xcalloc(numsectors, sizeof(int64_t));
        for (int32_t i = 0; i < exploreNodes; i++)
            if (exploreReach[i] && !exploreSeen[i])
                area[g_nav.nodes[i].sect] += Explore_NodeArea(&g_nav.nodes[i]);
        for (int k = 0; k < 8; k++)
        {
            int32_t best = -1;
            for (int32_t s = 0; s < numsectors; s++)
                if (area[s] > 0 && (best < 0 || area[s] > area[best]))
                    best = s;
            if (best < 0)
                break;
            fprintf(f, "%s[%d, %" PRId64 "]", k ? ", " : "", best, area[best]);
            area[best] = 0;
        }
        Xfree(area);
    }
    fprintf(f, "]},\n");
}

// ---- Secret areas (observation only) ---------------------------------------
// Sectors with lotag 32767 at map load. For each: does the nav graph have
// nodes there, is it explorable (reachable from a spawn and back), did a bot
// get in, and the pickups in it and its neighbour sectors (a secret sector is
// often a small trigger inside the secret room).

#define EXPLORE_MAXSECRETS 64
#define EXPLORE_MAXSECRETITEMS 256
static int16_t secretSect[EXPLORE_MAXSECRETS];
static int32_t secretFound[EXPLORE_MAXSECRETS];  // Tick a bot first got in, or -1.
static int32_t secretTaken[EXPLORE_MAXSECRETS];  // Pickups taken from the area.
static int32_t numSecrets;
static int16_t secretItem[EXPLORE_MAXSECRETITEMS], secretItemOf[EXPLORE_MAXSECRETITEMS];
static uint8_t secretItemShown[EXPLORE_MAXSECRETITEMS];
static int32_t numSecretItems;

static bool Secrets_InArea(int32_t k, int16_t sect);

static inline bool Secrets_ItemShown(int16_t i)
{
    auto const spr = &sprite[i];
    return spr->statnum != MAXSTATUS && spr->xrepeat > 0 && spr->yrepeat > 0 && !(spr->cstat & 32768);
}

// ---- Stranded bots: a start node in a trap (no way back to the main graph
// component without flying; g_nav.nodeTrap). Observation only.

static int32_t  strandNodes;      // numNodes the array was made for.
static uint32_t strandGen;
static int32_t *strandSectTicks;  // Per sector: stranded bot-ticks there.

static void Strand_Reset(void)
{
    DO_FREE_AND_NULL(strandSectTicks);
    strandNodes = 0;
    if (!g_nav.built || g_nav.numNodes <= 0 || !g_nav.nodeTrap)
        return;
    strandNodes     = g_nav.numNodes;
    strandGen       = g_nav.generation;
    strandSectTicks = (int32_t *)Xcalloc(numsectors, sizeof(int32_t));
}

static void Strand_Visit(int playerNum)
{
    if (!strandSectTicks || strandGen != g_nav.generation || strandNodes != g_nav.numNodes)
        return;
    auto const p    = g_player[playerNum].ps;
    int32_t    node = botPaths[playerNum].startNode;
    if ((unsigned)node >= (unsigned)strandNodes)
        node = BotNav_NearestNode(&p->pos, p->cursectnum, 512);
    // On a trap node, or shut in behind a lock that opens only from its other
    // side and is shut.
    if (node < 0 || (!BotNav_IsTrap(node) && !(BotNav_ShutBy(node) >= 0 && BotPath_SectorLockedShut(BotNav_ShutBy(node)))))
        return;
    auto const m = &botMetrics[playerNum];
    // How it got there (a spawn, a fall in a fight, a guard that let go).
    if (bot_debug && m->strandTick != gameTick - 1)
    {
        auto const bp = &botPaths[playerNum];
        OSD_Printf("STRANDED p%d pos %d %d %d sect %d node %d ground %d vel %d %d %d health %d, wp %d/%d link %d goal sect %d, last %d %d %d\n", playerNum, p->pos.x,
                   p->pos.y, p->pos.z, p->cursectnum, node, p->on_ground, p->vel.x >> 14, p->vel.y >> 14, p->vel.z, sprite[p->i].extra, bp->cur, bp->len,
                   (bp->valid && bp->cur >= 0 && bp->cur < bp->len) ? bp->wp[bp->cur].linkType : -1, bp->valid ? bp->goalSect : -1, m->lastPos.x, m->lastPos.y,
                   m->lastPos.z);
    }
    m->strandTick = gameTick;
    m->strandedTicks++;
    if ((unsigned)p->cursectnum < (unsigned)numsectors)
        strandSectTicks[p->cursectnum]++;
}

static void Strand_WriteJSON(FILE *f)
{
    // The sectors where bots were stranded longest (bot-ticks), top 8.
    fprintf(f, "  \"stranded\": [");
    if (strandSectTicks)
    {
        int32_t done[8], nd = 0;
        for (int k = 0; k < 8; k++)
        {
            int32_t best = -1;
            for (int32_t s = 0; s < numsectors; s++)
            {
                bool used = false;
                for (int j = 0; j < nd; j++) used |= (done[j] == s);
                if (!used && strandSectTicks[s] > 0 && (best < 0 || strandSectTicks[s] > strandSectTicks[best]))
                    best = s;
            }
            if (best < 0)
                break;
            fprintf(f, "%s[%d, %d]", nd ? ", " : "", best, strandSectTicks[best]);
            done[nd++] = best;
        }
    }
    fprintf(f, "],\n");
}

static void Secrets_Reset(void)
{
    numSecrets = numSecretItems = 0;
    for (int16_t s = 0; s < numsectors && numSecrets < EXPLORE_MAXSECRETS; s++)
        if ((uint16_t)sector[s].lotag == 32767)
        {
            secretSect[numSecrets]  = s;
            secretFound[numSecrets] = -1;
            secretTaken[numSecrets] = 0;
            numSecrets++;
        }

    // Pickups in each secret area, watched for being taken (they turn
    // invisible until they respawn).
    for (int16_t i = 0; i < MAXSPRITES && numSecretItems < EXPLORE_MAXSECRETITEMS; i++)
    {
        if (sprite[i].statnum == MAXSTATUS || !BotNav_IsPickup(sprite[i].picnum))
            continue;
        for (int32_t k = 0; k < numSecrets; k++)
            if (Secrets_InArea(k, sprite[i].sectnum))
            {
                secretItem[numSecretItems]      = i;
                secretItemOf[numSecretItems]    = (int16_t)k;
                secretItemShown[numSecretItems] = Secrets_ItemShown(i);
                numSecretItems++;
                break;
            }
    }
}

static void Secrets_Tick(void)
{
    for (int32_t j = 0; j < numSecretItems; j++)
    {
        bool const shown = Secrets_ItemShown(secretItem[j]);
        if (secretItemShown[j] && !shown)
            secretTaken[secretItemOf[j]]++;
        secretItemShown[j] = shown;
    }
}

static void Secrets_Visit(int playerNum, int32_t elapsed)
{
    int16_t const s = g_player[playerNum].ps->cursectnum;
    for (int32_t i = 0; i < numSecrets; i++)
        if (secretSect[i] == s && secretFound[i] < 0)
            secretFound[i] = elapsed;
}

static bool Secrets_InArea(int32_t k, int16_t sect)
{
    int16_t const s = secretSect[k];
    if (sect == s)
        return true;
    for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
        if (wall[w].nextsector == sect)
            return true;
    return false;
}

static void Secrets_WriteJSON(FILE *f)
{
    fprintf(f, "  \"secrets\": [");
    for (int32_t k = 0; k < numSecrets; k++)
    {
        int16_t const s     = secretSect[k];
        int32_t       nodes = 0, reach = 0;
        if (g_nav.built && exploreReach && exploreGen == g_nav.generation)
            for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++) nodes++, reach += exploreReach[i];
        else if (g_nav.built)
            nodes = g_nav.sectNumNodes[s];

        int32_t items = 0;
        for (int32_t i = 0; i < MAXSPRITES; i++)
            if (sprite[i].statnum != MAXSTATUS && BotNav_IsPickup(sprite[i].picnum) && Secrets_InArea(k, sprite[i].sectnum))
                items++;

        int32_t jet = 0;
        if (g_nav.built && exploreJet && exploreGen == g_nav.generation)
            for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++) jet += exploreJet[i];

        fprintf(f, "%s{\"sect\": %d, \"nodes\": %d, \"explorable\": %d, \"jetpack\": %d, \"found\": %d, \"items\": %d, \"taken\": %d, \"gate\": [",
                k ? ", " : "", s, nodes, reach, jet, secretFound[k] >= 0 ? secretFound[k] / REALGAMETICSPERSEC : -1, items, secretTaken[k]);

        // Not explorable: the sector chain from it to the nearest explorable
        // sector (what stands between the bots and the secret).
        if (!reach && exploreSectArea)
        {
            int16_t *parent = (int16_t *)Xmalloc(numsectors * sizeof(int16_t));
            int16_t *queue  = (int16_t *)Xmalloc(numsectors * sizeof(int16_t));
            for (int32_t i = 0; i < numsectors; i++) parent[i] = -2;
            int32_t h = 0, t = 0, found = -1;
            parent[s] = -1, queue[t++] = s;
            while (h < t && found < 0)
            {
                int16_t const c = queue[h++];
                for (int32_t w = sector[c].wallptr, we = w + sector[c].wallnum; w < we; w++)
                {
                    int16_t const ns = wall[w].nextsector;
                    if (ns < 0 || parent[ns] != -2)
                        continue;
                    parent[ns] = c, queue[t++] = ns;
                    if (exploreSectArea[ns] > 0)
                    {
                        found = ns;
                        break;
                    }
                }
            }
            int16_t chain[12];
            int32_t len = 0;
            for (int32_t c = found; c >= 0 && len < 12; c = parent[c]) chain[len++] = (int16_t)c;
            for (int32_t n = 0; n < len; n++) fprintf(f, "%s%d", n ? ", " : "", chain[n]);
            Xfree(parent);
            Xfree(queue);

            // Why the first step from the explorable side towards the secret
            // is not linked (the next sector on the chain that has nodes).
            char reason[96] = "";
            if (len >= 2 && numplayers < 2)
                for (int32_t n = 1; n < len; n++)
                    if (g_nav.sectNumNodes[chain[n]] > 0 || n == len - 1)
                    {
                        BotNav_WhyReason(chain[0], chain[n], reason, sizeof(reason));
                        break;
                    }
            fprintf(f, "], \"why\": \"%s\"}", reason);
            continue;
        }
        fprintf(f, "]}");
    }
    fprintf(f, "],\n");
}

// ---- Sim validation -------------------------------------------------------

typedef struct
{
    int64_t samples, exact, skipped;
    int64_t sumErrXY, sumErrZ;
    int32_t maxErrXY, maxErrZ;
    int64_t within16;      // samples with xy err <= 16 and z err <= 256
    int64_t byMode[4][2];  // [ground, air, water, jetpack][samples, within16]
} SimStats_t;

static int32_t     simTestOn;
static SimStats_t  simStats;
static BotSimState simPredicted[MAXPLAYERS];
static uint8_t     simValid[MAXPLAYERS];

// ---- Nav test / trace -----------------------------------------------------

static int32_t navTestTicks = -1;  // -1 = off.
static int32_t navTestElapsed;
static char    navTestFile[BMAX_PATH] = "bot_navtest.json";

static int32_t traceplayer = -1;
static int32_t giveJetpackPending;  // Test cheat: give every bot a full jetpack once the map runs.
static FILE   *traceFile;

static void BotDebug_MeasurePhysics(int playerNum);

static void BotDebug_ResetMetrics(void)
{
    Bmemset(botMetrics, 0, sizeof(botMetrics));
    for (int i = 0; i < MAXPLAYERS; i++) botMetrics[i].wasDead = 1;  // The first life begins on the first tick alive.
    Bmemset(&simStats, 0, sizeof(simStats));
    Bmemset(simValid, 0, sizeof(simValid));

    for (int ALL_PLAYERS(i))
    {
        if (g_player[i].ps == NULL)
            continue;
        botMetrics[i].lastPos   = g_player[i].ps->pos;
        botMetrics[i].windowPos = g_player[i].ps->pos;
    }
}

void BotDebug_MapLoaded(void)
{
    BotDebug_ResetMetrics();
    Explore_Reset();
    Secrets_Reset();
    Strand_Reset();
    navTestElapsed = 0;
}

static int BotDebug_SimMode(BotSimState const *st)
{
    if (st->jetpack_on)
        return 3;
    if (st->lastLotag == ST_2_UNDERWATER)
        return 2;
    return st->on_ground ? 0 : 1;
}

void BotDebug_PrePlayerInput(int playerNum)
{
    if (!simTestOn)
        return;

    auto const p        = g_player[playerNum].ps;
    simValid[playerNum] = 0;

    if (p->dead_flag || sprite[p->i].extra <= 0 || p->newowner >= 0 || p->transporter_hold || p->fist_incs || ud.pause_on)
    {
        simStats.skipped++;
        return;
    }

    BotSimState st;
    BotSim_FromPlayer(playerNum, &st);

    BotSimInput in;
    in.fvel = g_player[playerNum].inputBits->fvel;
    in.svel = g_player[playerNum].inputBits->svel;
    in.bits = g_player[playerNum].inputBits->bits;

    BotSim_Step(&st, &in);

    simPredicted[playerNum] = st;
    simValid[playerNum]     = 1;
}

void BotDebug_PostPlayerInput(int playerNum)
{
    if (!simTestOn || !simValid[playerNum])
        return;

    auto const p  = g_player[playerNum].ps;
    auto const pr = &simPredicted[playerNum];

    // Weapon halts (kicking, tripbombs) and on_warping_sector are not modelled.
    if (p->knee_incs > 0 || p->access_incs > 0 || p->on_warping_sector)
    {
        simStats.skipped++;
        return;
    }

    int32_t const errXY = ksqrt((uint32_t)((p->pos.x - pr->pos.x) * (p->pos.x - pr->pos.x) + (p->pos.y - pr->pos.y) * (p->pos.y - pr->pos.y)));
    int32_t const errZ  = klabs(p->pos.z - pr->pos.z);
    int const     mode  = BotDebug_SimMode(pr);
    bool const    good  = (errXY <= 16 && errZ <= 256);

    simStats.samples++;
    simStats.sumErrXY += errXY;
    simStats.sumErrZ += errZ;
    simStats.maxErrXY = max(simStats.maxErrXY, errXY);
    simStats.maxErrZ  = max(simStats.maxErrZ, errZ);
    simStats.byMode[mode][0]++;

    if (errXY == 0 && errZ == 0)
        simStats.exact++;

    if (good)
    {
        simStats.within16++;
        simStats.byMode[mode][1]++;
    }
    else if (bot_debug >= 2)
    {
        OSD_Printf("simtest: p%d mode %d errXY %d errZ %d (sect %d, lotag %d)\n", playerNum, mode, errXY, errZ, p->cursectnum,
                   p->cursectnum >= 0 ? sector[p->cursectnum].lotag : -1);
    }
}

void BotDebug_AddThinkTime(int playerNum, uint64_t perfTicks)
{
    botMetrics[playerNum].thinkTicks += perfTicks;
    botMetrics[playerNum].thinkCalls++;
}

// Damage to a player, as A_IncurDamage applies it (observation only). The
// weapon is the attacker's current one, except for delayed explosives.
static struct
{
    uint32_t tick;
    int32_t  weapon, impact, aimDist, targetDist, hitKind, closing;
    vec3_t   pos;
} botLastShot[MAXPLAYERS];

static struct
{
    int32_t  cur, prev;
    uint32_t curSince, prevLeft;
} botGoalHist[MAXPLAYERS];

void BotDebug_NoteGoal(int playerNum, int32_t goalId, int ctx)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;
    auto const h = &botGoalHist[playerNum];
    if (goalId == h->cur)
        return;
    // A -> B -> A, with B held under three seconds and A left under three seconds ago.
    if (bot_debug >= 2 && goalId == h->prev && gameTick - h->prevLeft < 90)
        OSD_Printf("FLIP p%d goal %d -> %d -> %d, away %d ticks, ctx %d\n", playerNum, goalId, h->cur, goalId, (int)(gameTick - h->prevLeft), ctx);
    h->prev = h->cur, h->prevLeft = gameTick;
    h->cur = goalId, h->curSince = gameTick;
}

// Back and forth: a bot whose direction of travel turns round twice within two
// seconds (DITHER line, with what it was heading for both times).
static struct
{
    vec2_t   hist[16];  // Movement over each of the last 16 half-seconds' ticks (ring of per-tick positions).
    uint32_t lastRev, lastSee;
    int32_t  lastRevGoal, seeTicks;
} botDither[MAXPLAYERS];

static void BotDebug_TrackDither(void)
{
    for (int32_t ALL_PLAYERS(i))
    {
        auto const ps = g_player[i].ps;
        if (ps == NULL || !g_player[i].isBot)
            continue;
        auto const   dh  = &botDither[i];
        if (botAI[i].statSeeTicks != dh->seeTicks)
            dh->seeTicks = botAI[i].statSeeTicks, dh->lastSee = gameTick;
        int const    k   = gameTick & 15;
        vec2_t const now = { ps->pos.x, ps->pos.y };
        // Movement over the last 5 ticks against the 5 before them.
        vec2_t const a = dh->hist[(k - 5) & 15], b = dh->hist[(k - 10) & 15];
        dh->hist[k]    = now;
        if (ps->dead_flag || gameTick < 16)
            continue;
        vec2_t const v1 = { now.x - a.x, now.y - a.y }, v0 = { a.x - b.x, a.y - b.y };
        if (klabs(v1.x) + klabs(v1.y) < 120 || klabs(v0.x) + klabs(v0.y) < 120 || klabs(v1.x) + klabs(v1.y) > 2000 || klabs(v0.x) + klabs(v0.y) > 2000)
            continue;
        if (klabs(G_GetAngleDelta(getangle(v0.x, v0.y), getangle(v1.x, v1.y))) < 768)
            continue;
        if (gameTick - dh->lastRev < 8)
            continue;  // The same turn.
        if (dh->lastRev && gameTick - dh->lastRev < 60)
            OSD_Printf("DITHER p%d pos %d %d sect %d goal %d then %d, %d ticks apart, saw %d ago, wp %d/%d link %d\n", i, ps->pos.x, ps->pos.y, ps->cursectnum,
                       dh->lastRevGoal, botGoalHist[i].cur, (int)(gameTick - dh->lastRev), (int)min<uint32_t>(gameTick - dh->lastSee, 9999), botPaths[i].cur,
                       botPaths[i].len, (botPaths[i].valid && botPaths[i].cur < botPaths[i].len) ? botPaths[i].wp[botPaths[i].cur].linkType : -1);
        dh->lastRev = gameTick, dh->lastRevGoal = botGoalHist[i].cur;
    }
}

// Each player's own rocket nearest to them, as last seen in flight.
static struct
{
    uint32_t tick;
    int32_t  dist, flown, dz, sprite;
} botNearRocket[MAXPLAYERS];
static vec3_t botRocketStart[MAXSPRITES];
static uint8_t botRocketSeen[MAXSPRITES];

static void BotDebug_TrackRockets(void)
{
    static uint8_t seenNow[MAXSPRITES];
    Bmemset(seenNow, 0, sizeof(seenNow));
    for (int32_t i = headspritestat[STAT_PROJECTILE]; i >= 0; i = nextspritestat[i])
    {
        if (sprite[i].picnum != RPG || (unsigned)sprite[i].owner >= MAXSPRITES || sprite[sprite[i].owner].picnum != APLAYER)
            continue;
        int const pl = sprite[sprite[i].owner].yvel;
        if ((unsigned)pl >= MAXPLAYERS || g_player[pl].ps == NULL)
            continue;
        seenNow[i] = 1;
        if (!botRocketSeen[i])
            botRocketStart[i] = sprite[i].xyz;
        auto const    ps = g_player[pl].ps;
        int32_t const d  = FindDistance2D(sprite[i].x - ps->pos.x, sprite[i].y - ps->pos.y);
        if (botNearRocket[pl].tick != (uint32_t)gameTick || d < botNearRocket[pl].dist)
            botNearRocket[pl] = { (uint32_t)gameTick, d, (int32_t)FindDistance2D(sprite[i].x - botRocketStart[i].x, sprite[i].y - botRocketStart[i].y),
                                  (sprite[i].z - ps->pos.z) >> 8, i };
    }
    Bmemcpy(botRocketSeen, seenNow, sizeof(seenNow));
}

void BotDebug_NoteShot(int playerNum, int weapon, int impact, int aimDist, int targetDist, int hitKind, int closing)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == NULL)
        return;
    botLastShot[playerNum] = { (uint32_t)gameTick, weapon, impact, aimDist, targetDist, hitKind, closing, g_player[playerNum].ps->pos };
}

void BotDebug_PlayerHit(int victim, int attackerSprite, int picnum, int damage)
{
    if ((unsigned)victim >= MAXPLAYERS || damage <= 0 || g_player[victim].ps == NULL || g_player[victim].ps->dead_flag)
        return;
    damage = min(damage, max<int>(sprite[g_player[victim].ps->i].extra, 0));
    int const attacker = ((unsigned)attackerSprite < MAXSPRITES && sprite[attackerSprite].picnum == APLAYER) ? sprite[attackerSprite].yvel : -1;
    if (attacker == victim)
    {
        botMetrics[victim].dmgSelf += damage;
        return;
    }
    if ((unsigned)attacker >= MAXPLAYERS || g_player[attacker].ps == NULL)
        return;
    botMetrics[victim].dmgTaken += damage;
    auto const m = &botMetrics[attacker];
    m->dmgDealt += damage;
    m->hitsDealt++;
    int weapon = g_player[attacker].ps->curr_weapon;
    switch (tileGetMapping(picnum))
    {
        case HEAVYHBOMB__: weapon = HANDBOMB_WEAPON; break;
        case TRIPBOMB__: weapon = TRIPBOMB_WEAPON; break;
        case KNEE__: weapon = KNEE_WEAPON; break;
    }
    if ((unsigned)weapon < MAX_WEAPONS)
        m->dmgByWeapon[weapon] += damage;
}

// What a bot that did not get anywhere this second was doing (STUCKBY_*).
static int BotDebug_StuckWhy(int playerNum, int32_t seeTicks, bool turned)
{
    auto const bp = &botPaths[playerNum];
    if (seeTicks >= REALGAMETICSPERSEC / 4)
        return STUCKBY_FIGHT;
    if (bp->liftWaitLast > 0 && gameTick - bp->liftWaitLast <= REALGAMETICSPERSEC)
        return STUCKBY_LIFT;
    if ((bp->swingWaitLast > 0 && gameTick - bp->swingWaitLast <= REALGAMETICSPERSEC)
        || (bp->switchWaitLast > 0 && gameTick - bp->switchWaitLast <= REALGAMETICSPERSEC))
        return STUCKBY_DOOR;  // Keeping clear of a swing door, or at a switch.
    if (bp->blastSect >= 0 || gameTick < bp->fanUntil)
        return STUCKBY_BLAST;
    if (bp->noWay)
        return STUCKBY_NOWAY;
    if (gameTick - bp->lastCallTick > REALGAMETICSPERSEC / 2)
        return STUCKBY_NOCALL;
    // A weapon or health that was just taken: a bot stands on its spot for the
    // last seconds before it is back (dukebot.cpp, DukeBot_RespawnSlack), as a
    // player does. A fifth of the "dumb" seconds were these.
    auto const ai = &botAI[playerNum];
    if ((bp->dbgCtx & BOTPATH_CTX_ITEM) && ai->goalSprite >= 0 && sprite[ai->goalSprite].statnum != MAXSTATUS && (sprite[ai->goalSprite].cstat & 32768)
        && (!bp->valid || bp->cur >= bp->len - 1))
        return STUCKBY_WAIT;
    // Got what it came for within the second and ran back the way it came (an
    // item at a dead end, a goal in a corner): over half of the "dumb" path
    // seconds were these, one second long each.
    if (turned)
        return STUCKBY_TURN;
    if (!bp->valid)
        return STUCKBY_NOPLAN;
    return STUCKBY_PATH;
}

static void BotDebug_UpdateMetrics(void)
{
    for (int ALL_PLAYERS(i))
    {
        auto const p = g_player[i].ps;
        auto       m = &botMetrics[i];

        if (p == NULL)
            continue;

        // Frozen by the freezer counts as dead: no health, palette 1, and
        // dead_flag stays unset until the respawn (or a thaw with 1 health,
        // which then counts as a new life).
        bool const dead = (p->dead_flag != 0) || (p->i >= 0 && sprite[p->i].extra <= 0 && sprite[p->i].pal == 1);

        if (dead)
        {
            if (!m->wasDead)
            {
                m->deaths++;
                if (p->falling_counter > 9)
                    m->fallDeaths++;

                if (bot_debug && g_player[i].isBot)
                {
                    auto const bp = &botPaths[i];
                    auto const wp = (bp->valid && bp->cur < bp->len) ? &bp->wp[bp->cur] : NULL;
                    int const killer = ((unsigned)p->wackedbyactor < MAXSPRITES && sprite[p->wackedbyactor].picnum == APLAYER) ? sprite[p->wackedbyactor].yvel : -1;
                    OSD_Printf(
                    "DEATH p%d pos %d %d %d sect %d (lotag %d floorpic %d) falling %d frag_ps %d wp link %d flags %d by p%d pic %d weapon %d air %d scuba %d\n", i,
                    p->pos.x, p->pos.y, p->pos.z, p->cursectnum, p->cursectnum >= 0 ? (int)sector[p->cursectnum].lotag : -1,
                    p->cursectnum >= 0 ? (int)sector[p->cursectnum].floorpicnum : -1, p->falling_counter, p->frag_ps, wp ? wp->linkType : -1,
                    wp ? wp->linkFlags : -1, killer, (int)actor[p->i].htpicnum, killer >= 0 ? (int)g_player[killer].ps->curr_weapon : -1, (int)p->airleft,
                    (int)p->inv_amount[GET_SCUBA]);
                    if (killer == i)
                    {
                        auto const ls = &botLastShot[i];
                        OSD_Printf("SELFKILL p%d pic %d shot %d ticks ago weapon %d impact %d aimDist %d targetDist %d hit %d closing %d moved %d\n", i,
                                   (int)actor[p->i].htpicnum, (int)(gameTick - ls->tick), ls->weapon, ls->impact, ls->aimDist, ls->targetDist, ls->hitKind,
                                   ls->closing, (int)FindDistance2D(p->pos.x - ls->pos.x, p->pos.y - ls->pos.y));
                        auto const nr = &botNearRocket[i];
                        OSD_Printf("SELFROCKET p%d seen %d ticks ago dist %d flown %d dz %d\n", i, (int)(gameTick - nr->tick), nr->dist, nr->flown, nr->dz);
                    }
                }
            }
            m->wasDead     = 1;
            for (int w = 0; w < MAX_WEAPONS; w++) m->prevAmmo[w] = p->ammo_amount[w];
            m->lastPos     = p->pos;
            m->windowPos   = p->pos;
            m->windowTicks = 0;
            m->windowDist  = 0;
            m->windowSee   = botAI[i].statSeeTicks;
            continue;
        }

        // Ammo spent: drops while alive (respawn resets are skipped above).
        for (int w = 0; w < MAX_WEAPONS; w++)
        {
            if (!m->wasDead && p->ammo_amount[w] < m->prevAmmo[w])
                m->ammoSpent[w] += m->prevAmmo[w] - p->ammo_amount[w];
            m->prevAmmo[w] = p->ammo_amount[w];
        }

        if (m->wasDead)
        {
            m->wasDead   = 0;
            m->lastPos   = p->pos;
            m->windowPos  = p->pos;
            m->windowDist = 0;
            m->windowSee  = botAI[i].statSeeTicks;
            m->prevSee    = botAI[i].statSeeTicks;
            m->lifeTicks = 0;
            m->hadGun    = 0;
            m->lives++;
        }

        m->aliveTicks++;
        {
            int const w = (unsigned)p->curr_weapon < MAX_WEAPONS ? p->curr_weapon : 0;
            m->heldW[w]++;
            if (botAI[i].statSeeTicks != m->prevSee)
                m->seeW[w]++;
            m->prevSee = botAI[i].statSeeTicks;
            static int const guns[] = { SHOTGUN_WEAPON, CHAINGUN_WEAPON, RPG_WEAPON, DEVISTATOR_WEAPON, FREEZE_WEAPON, GROW_WEAPON };
            bool gun = false, held = false;
            for (int k : guns)
                if (p->gotweapon[k] && p->ammo_amount[k] > 0)
                    gun = true, held |= (w == k);
            if (gun)
            {
                m->gunTicks++;
                m->gunHeld += held;
                if (!m->hadGun)
                    m->hadGun = 1, m->gunLives++, m->gunDelay += m->lifeTicks;
            }
            m->lifeTicks++;
        }
        if (g_player[i].isBot)
        {
            Explore_Visit(i), Secrets_Visit(i, navTestElapsed), Strand_Visit(i);
            int32_t const gets = botPaths[i].goalsReached + botAI[i].itemsPicked;
            if (gets != m->prevGets)
                m->prevGets = gets, m->lastGetTick = gameTick;
        }

        int32_t const step = ldist(&m->lastPos, &p->pos);
        if (step < 2048)  // Bigger jumps are teleports/respawns.
            m->distance += step, m->windowDist += step;
        m->lastPos = p->pos;

        if (++m->windowTicks >= REALGAMETICSPERSEC)
        {
            // Under 256 units on the map and under 64 in height: a long fall,
            // a lift ride or sinking after a dive is not standing still.
            if (ldist(&m->windowPos, &p->pos) < 256 && klabs(m->windowPos.z - p->pos.z) < (64 << 8))
            {
                m->stuckSeconds++;
                if (g_player[i].isBot)
                {
                    int32_t const got = m->lastGetTick > 0 ? (int32_t)(gameTick - m->lastGetTick) : -1;
                    int const     why = BotDebug_StuckWhy(i, botAI[i].statSeeTicks - m->windowSee, m->windowDist >= 512 && got >= 0 && got <= REALGAMETICSPERSEC);
                    m->stuckBy[why]++;
                    if (bot_debug && (why >= STUCKBY_NOPLAN || why == STUCKBY_DOOR))
                    {
                        // A dumb stuck second: what the bot was after and why it
                        // had no plan or got nowhere (tools/bottest/stuckwhy.py).
                        // Door seconds too, for stuckwhy.py --door.
                        auto const bp = &botPaths[i];
                        auto const ai = &botAI[i];
                        // What holds the bot up: a sprite (its number), or -1.
                        int32_t ceilZ, ceilHit, floorZ, floorHit;
                        vec3_t  probe = p->pos;
                        getzrange(&probe, p->cursectnum, &ceilZ, &ceilHit, &floorZ, &floorHit, 163L, CLIPMASK0);
                        int32_t const on = ((floorHit & 49152) == 49152) ? (floorHit & (MAXSPRITES - 1)) : -1;
                        OSD_Printf(
                        "STUCKW p%d %s pos %d %d %d sect %d ctx %d goal sect %d node %d valid %d wp %d/%d partial %d unreached %d noway %d "
                        "planned %d ago, failgoal %d for %d, detour %d, blast %d, roam %d, item %d hidden %d, player %d, confined %d, giveup %d, on %d pic %d floor "
                        "%d, ground %d jet %d velz %d hold %d actorfloor %d link %d lsect %d moved %d got %d\n",
                        i, stuckByName[why], p->pos.x, p->pos.y, p->pos.z, p->cursectnum, bp->dbgCtx, bp->goalSect, bp->goalNode, bp->valid, bp->cur, bp->len,
                        bp->partial, bp->unreached, bp->noWay, gameTick - bp->planTick, bp->failGoalNode, max(bp->failUntil - gameTick, 0), bp->detourSwitch,
                        bp->blastSect, ai->roamNode, ai->goalSprite, ai->goalSprite >= 0 && (sprite[ai->goalSprite].cstat & 32768), ai->goalPlayer,
                        ai->confinedUntil > gameTick, bp->giveUpUntil > gameTick ? bp->giveUpSect : -1, on, on >= 0 ? (int)sprite[on].picnum : -1,
                        (unsigned)p->cursectnum < (unsigned)numsectors ? getflorzofslope(p->cursectnum, p->pos.x, p->pos.y) : 0, p->on_ground, p->jetpack_on,
                        p->vel.z, p->transporter_hold, (int32_t)actor[p->i].floorz, (bp->cur >= 0 && bp->cur < bp->len) ? bp->wp[bp->cur].linkType : -1,
                        (bp->cur >= 0 && bp->cur < bp->len) ? bp->wp[bp->cur].linkSect : -1, m->windowDist, got);
                    }
                }
            }
            m->windowPos   = p->pos;
            m->windowTicks = 0;
            m->windowDist  = 0;
            m->windowSee   = botAI[i].statSeeTicks;
        }
    }
}

static void BotDebug_WriteTrace(void)
{
    if (traceplayer < 0 || traceFile == NULL || traceplayer >= ud.multimode)
        return;

    auto const p  = g_player[traceplayer].ps;
    auto const in = g_player[traceplayer].inputBits;

    fprintf(traceFile, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%u,%d,%d,%d,%d\n", gameTick, p->pos.x, p->pos.y, p->pos.z, p->cursectnum, p->vel.x, p->vel.y, p->vel.z,
            in->fvel, in->svel, in->bits, p->on_ground, p->jetpack_on, p->falling_counter, (int)sprite[p->i].extra);
}

static void BotDebug_WriteReport(char const *fileName)
{
    FILE *f = Bfopen(fileName, "w");
    if (f == NULL)
    {
        OSD_Printf("bot_navtest: could not open %s\n", fileName);
        return;
    }

    auto const     mapInfo = &g_mapInfo[ud.volume_number * MAXLEVELS + ud.level_number];
    uint64_t const freq    = max<uint64_t>(timerGetPerformanceFrequency(), 1);

    fprintf(f, "{\n");
    fprintf(f, "  \"map\": \"%s\",\n", (mapInfo->filename != NULL) ? mapInfo->filename : currentboardfilename);
    fprintf(f, "  \"ticks\": %d,\n", navTestElapsed);
    fprintf(f, "  \"numsectors\": %d,\n  \"numwalls\": %d,\n", numsectors, numwalls);

    BotNav_WriteReportJSON(f);
    Explore_WriteJSON(f);
    Secrets_WriteJSON(f);
    Strand_WriteJSON(f);

    fprintf(f,
            "  \"simtest\": {\"samples\": %" PRId64 ", \"exact\": %" PRId64 ", \"within16\": %" PRId64 ", \"skipped\": %" PRId64 ", \"meanErrXY\": %" PRId64
            ", \"meanErrZ\": %" PRId64 ", \"maxErrXY\": %d, \"maxErrZ\": %d, \"modes\": [",
            simStats.samples, simStats.exact, simStats.within16, simStats.skipped, simStats.samples ? simStats.sumErrXY / simStats.samples : 0,
            simStats.samples ? simStats.sumErrZ / simStats.samples : 0, simStats.maxErrXY, simStats.maxErrZ);
    for (int i = 0; i < 4; i++) fprintf(f, "%s[%" PRId64 ", %" PRId64 "]", i ? ", " : "", simStats.byMode[i][0], simStats.byMode[i][1]);
    fprintf(f, "]},\n");

    fprintf(f, "  \"bots\": [\n");
    bool first = true;
    for (int ALL_PLAYERS(i))
    {
        if (!g_player[i].isBot)
            continue;

        auto const    m          = &botMetrics[i];
        auto const    p          = g_player[i].ps;
        int64_t const usPerThink = m->thinkCalls ? (int64_t)(m->thinkTicks * 1000000 / freq) / m->thinkCalls : 0;

        fprintf(f,
                "%s    {\"player\": %d, \"name\": \"%s\", \"distance\": %" PRId64 ", \"aliveTicks\": %d, \"stuckSeconds\": %d, \"deaths\": %d, "
                "\"fallDeaths\": %d, \"frags\": %d, \"usPerThink\": %" PRId64 "",
                first ? "" : ",\n", i, g_player[i].user_name, m->distance, m->aliveTicks, m->stuckSeconds, m->deaths, m->fallDeaths, p->frag - p->fraggedself,
                usPerThink);
        BotNav_WriteBotJSON(f, i);
        BotPath_WriteJSON(f, i);
        fprintf(f, ", \"itemsPicked\": %d, \"strandedTicks\": %d", botAI[i].itemsPicked, m->strandedTicks);
        fprintf(f, ", \"kills\": %d, \"suicides\": %d, \"dmgDealt\": %d, \"dmgTaken\": %d, \"dmgSelf\": %d, \"hits\": %d, \"seeTicks\": %d, \"fireTicks\": %d, \"ab\": %d",
                p->frag, p->fraggedself, m->dmgDealt, m->dmgTaken, m->dmgSelf, m->hitsDealt, botAI[i].statSeeTicks, botAI[i].statFireTicks,
                (bot_ab && numplayers < 2) ? (bot_ab == 2 || (i & 1)) : -1);
        fprintf(f, ", \"stuckBy\": {");
        for (int k = 0; k < STUCKBY_NUM; k++) fprintf(f, "%s\"%s\": %d", k ? ", " : "", stuckByName[k], m->stuckBy[k]);
        fprintf(f, "}");
        fprintf(f, ", \"dmgW\": [");
        for (int w = 0; w < MAX_WEAPONS; w++) fprintf(f, "%s%d", w ? ", " : "", m->dmgByWeapon[w]);
        fprintf(f, "], \"victims\": [");
        for (int j = 0; j < ud.multimode; j++) fprintf(f, "%s%d", j ? ", " : "", (int)g_player[i].frags[j]);
        fprintf(f, "], \"ammoW\": [");
        for (int w = 0; w < MAX_WEAPONS; w++) fprintf(f, "%s%d", w ? ", " : "", m->ammoSpent[w]);
        fprintf(f, "], \"heldW\": [");
        for (int w = 0; w < MAX_WEAPONS; w++) fprintf(f, "%s%d", w ? ", " : "", m->heldW[w]);
        fprintf(f, "], \"seeW\": [");
        for (int w = 0; w < MAX_WEAPONS; w++) fprintf(f, "%s%d", w ? ", " : "", m->seeW[w]);
        fprintf(f, "], \"lives\": %d, \"gunLives\": %d, \"gunDelay\": %" PRId64 ", \"gunTicks\": %d, \"gunHeld\": %d", m->lives, m->gunLives, m->gunDelay, m->gunTicks, m->gunHeld);
        fprintf(f, "}");
        first = false;
    }
    fprintf(f, "\n  ]\n}\n");
    Bfclose(f);

    OSD_Printf("bot_navtest: wrote %s\n", fileName);
}

// bot_at: console commands scheduled for a game tick (offline tests: a
// bot_mark or bot_nav_dump mid-match, a bot_goto after the bots spread out).
static struct
{
    int32_t tick;
    char    cmd[120];
} botAt[16];
static int32_t botAtCount;

static int osdcmd_bot_at(osdcmdptr_t parm)
{
    if (numplayers > 1)
    {
        OSD_Printf("bot_at: offline tests only\n");
        return OSDCMD_OK;
    }
    if (parm->numparms < 2)
        return OSDCMD_SHOWHELP;
    if (botAtCount >= (int32_t)ARRAY_SIZE(botAt))
    {
        OSD_Printf("bot_at: queue full\n");
        return OSDCMD_OK;
    }
    auto e  = &botAt[botAtCount++];
    e->tick = Batol(parm->parms[0]);
    e->cmd[0] = 0;
    for (int i = 1, o = 0; i < parm->numparms && o < (int)sizeof(e->cmd) - 2; i++)
        o += Bsnprintf(e->cmd + o, sizeof(e->cmd) - o, "%s%s", i > 1 ? " " : "", parm->parms[i]);
    return OSDCMD_OK;
}

static void BotDebug_ViewTick(void);
static void BotDebug_SetView(int32_t p);
static bool BotDebug_Offline(void);

// bot_clip: (offline) save the frames of a stretch of the match from one
// player's eyes as raw RGB, one frame per game tick, for a video of a moment
// found in the logs. Matches repeat exactly for a map and seed, so the moment
// is found in one run and filmed in the next. Display only: it sets the view
// and bot_turbo and reads the frame buffer.
static struct
{
    int32_t from, to, player;
    char    name[48];
} botClip[16];
static int32_t     botClipCount, botClipSavedTurbo;
static buildvfs_FILE botClipFile;
static bool        botClipFrameDue;
static int32_t     botClipFrames;

static int osdcmd_bot_clip(osdcmdptr_t parm)
{
    if (!BotDebug_Offline())
    {
        OSD_Printf("bot_clip: offline only\n");
        return OSDCMD_OK;
    }
    if (parm->numparms < 4)
        return OSDCMD_SHOWHELP;
    if (botClipCount >= (int32_t)ARRAY_SIZE(botClip))
    {
        OSD_Printf("bot_clip: queue full\n");
        return OSDCMD_OK;
    }
    auto c    = &botClip[botClipCount++];
    c->from   = Batol(parm->parms[0]);
    c->to     = Batol(parm->parms[1]);
    c->player = Batol(parm->parms[2]);
    Bstrncpyz(c->name, parm->parms[3], sizeof(c->name));
    return OSDCMD_OK;
}

static void BotDebug_ClipTick(void)
{
    if (!BotDebug_Offline())
    {
        // A netgame began: drop the queue and give back what a running clip took.
        if (botClipFile)
        {
            buildvfs_fclose(botClipFile);
            botClipFile = nullptr;
            bot_turbo   = botClipSavedTurbo;
            screenpeek  = myconnectindex;
        }
        botClipCount    = 0;
        botClipFrameDue = false;
        return;
    }
    if (botClipFile && (botClipCount == 0 || gameTick > botClip[0].to))
    {
        buildvfs_fclose(botClipFile);
        botClipFile = nullptr;
        bot_turbo   = botClipSavedTurbo;
        OSD_Printf("bot_clip: %s done at tick %d (%dx%d, %d frames)\n", botClip[0].name, (int)gameTick, xdim, ydim, botClipFrames);
        botClipFrames = 0;
        for (int32_t j = 1; j < botClipCount; j++) botClip[j - 1] = botClip[j];
        botClipCount--;
    }
    if (!botClipFile && botClipCount > 0 && gameTick >= botClip[0].from)
    {
        char fn[80];
        Bsnprintf(fn, sizeof(fn), "clip_%s.rgb", botClip[0].name);
        botClipFile = buildvfs_fopen_write(fn);
        if (!botClipFile)
        {
            botClipCount = 0;
            return;
        }
        if (videoGetRenderMode() != REND_CLASSIC)
            OSD_Printf("bot_clip: no frames are saved outside the software renderer\n");
        botClipSavedTurbo = bot_turbo;
        bot_turbo         = 1;
        BotDebug_SetView(botClip[0].player);
    }
    if (botClipFile)
    {
        if (screenpeek != botClip[0].player)
            BotDebug_SetView(botClip[0].player);
        botClipFrameDue = true;
        // One tick a frame: drop the backlog, so the main loop draws before the
        // next tick (local timing only; the clock is not game state offline).
        totalclock = ototalclock;
    }
}

// Called once a frame, after the view is drawn and before it is shown.
void BotDebug_FrameDrawn(void)
{
    if (!botClipFile || !botClipFrameDue || videoGetRenderMode() != REND_CLASSIC)
        return;
    botClipFrameDue = false;
    botClipFrames++;
    static uint8_t row[MAXXDIM * 3];
    videoBeginDrawing();
    for (int y = 0; y < ydim; y++)
    {
        uint8_t const *src = (uint8_t const *)frameplace + ylookup[y];
        for (int x = 0; x < xdim; x++)
        {
            auto const &c  = curpalettefaded[src[x]];
            row[x * 3]     = c.r;
            row[x * 3 + 1] = c.g;
            row[x * 3 + 2] = c.b;
        }
        buildvfs_fwrite(row, 3, xdim, botClipFile);
    }
    videoEndDrawing();
}

void BotDebug_EndTick(void)
{
    if (ud.pause_on)
        return;

    if (bot_debug)
        BotDebug_TrackRockets();
    if (bot_debug >= 2)
        BotDebug_TrackDither();

    // Due bot_at commands, in the order given.
    for (int32_t i = 0; i < botAtCount;)
        if (gameTick >= botAt[i].tick && numplayers < 2)
        {
            char cmd[120];
            Bstrncpyz(cmd, botAt[i].cmd, sizeof(cmd));
            for (int32_t j = i + 1; j < botAtCount; j++) botAt[j - 1] = botAt[j];
            botAtCount--;
            OSD_Dispatch(cmd);
        }
        else
            i++;

    if (giveJetpackPending)
    {
        giveJetpackPending = 0;
        // Offline test cheat only (re-checked: the command may predate a netgame).
        for (int ALL_PLAYERS(i))
            if (numplayers < 2 && g_player[i].isBot)
                g_player[i].ps->inv_amount[GET_JETPACK] = 1600;
    }

    // A tick stamp every second, so a log line can be tied to a game tick (bot_clip).
    if (bot_debug >= 1 && numplayers < 2 && gameTick % REALGAMETICSPERSEC == 0)
        OSD_Printf("TICK %d\n", (int)gameTick);

    BotDebug_ViewTick();
    BotDebug_ClipTick();
    BotDebug_UpdateMetrics();
    BotDebug_WriteTrace();

    if (navTestTicks >= 0)
    {
        if (navTestElapsed == 1 && bot_debug)
            BotDebug_MeasurePhysics(myconnectindex);

        Explore_Tick(navTestElapsed + 1);
        Secrets_Tick();
        if (++navTestElapsed >= navTestTicks)
        {
            BotDebug_WriteReport(navTestFile);
            navTestTicks = -1;
            if (traceFile)
            {
                Bfclose(traceFile);
                traceFile = NULL;
            }
            Net_SendQuit();
        }
    }
}

// ---- Console commands -----------------------------------------------------

static int osdcmd_bot_navtest(osdcmdptr_t parm)
{
    if (parm->numparms < 1)
        return OSDCMD_SHOWHELP;

    navTestTicks   = Batol(parm->parms[0]);
    navTestElapsed = 0;

    if (parm->numparms >= 2)
        Bstrncpyz(navTestFile, parm->parms[1], sizeof(navTestFile));

    simTestOn = 1;
    BotDebug_ResetMetrics();
    OSD_Printf("bot_navtest: running %d ticks, report -> %s\n", navTestTicks, navTestFile);
    return OSDCMD_OK;
}

static int osdcmd_bot_simtest(osdcmdptr_t parm)
{
    if (parm->numparms < 1)
        return OSDCMD_SHOWHELP;

    simTestOn = Batol(parm->parms[0]);
    Bmemset(&simStats, 0, sizeof(simStats));
    return OSDCMD_OK;
}

static int osdcmd_bot_trace(osdcmdptr_t parm)
{
    if (parm->numparms < 1)
        return OSDCMD_SHOWHELP;

    if (traceFile)
    {
        Bfclose(traceFile);
        traceFile = NULL;
    }

    traceplayer = Batol(parm->parms[0]);
    if (traceplayer < 0)
        return OSDCMD_OK;

    char const *fileName = (parm->numparms >= 2) ? parm->parms[1] : "bot_trace.csv";
    traceFile            = Bfopen(fileName, "w");
    if (traceFile)
        fprintf(traceFile, "tick,x,y,z,sect,velx,vely,velz,fvel,svel,bits,on_ground,jetpack_on,falling_counter,health\n");
    return OSDCMD_OK;
}

static int osdcmd_bot_stats(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);
    uint64_t const freq = max<uint64_t>(timerGetPerformanceFrequency(), 1);

    BotNav_PrintStats();

    for (int ALL_PLAYERS(i))
    {
        if (!g_player[i].isBot)
            continue;
        auto const m = &botMetrics[i];
        OSD_Printf("bot %d %s: dist %" PRId64 " stuck %ds deaths %d think %" PRId64 "us\n", i, g_player[i].user_name, m->distance, m->stuckSeconds, m->deaths,
                   m->thinkCalls ? (int64_t)(m->thinkTicks * 1000000 / freq) / m->thinkCalls : 0);
    }

    if (simStats.samples)
        OSD_Printf("simtest: %" PRId64 " samples, %" PRId64 " within tolerance, %" PRId64 " exact\n", simStats.samples, simStats.within16, simStats.exact);

    return OSDCMD_OK;
}

// Measure movement physics with BotSim from a player's current position
// (stand somewhere open and flat). Results feed the nav constants.
static void BotDebug_MeasurePhysics(int playerNum)
{
    BotSimState base;
    BotSim_FromPlayer(playerNum, &base);
    base.vel             = { 0, 0, 0 };
    base.on_ground       = 1;
    base.jetpack_on      = 0;
    base.jumping_counter = 0;
    base.jumping_toggle  = 0;
    base.hard_landing    = 0;
    base.falling_counter = 0;
    base.steroids        = 0;
    base.shrunk          = 0;
    base.runspeed        = g_playerFriction;

    // Find an open, flat, tall spot: the nav node with the longest free run.
    int32_t bestNode = -1, bestRun = 0, bestAng = 0;
    for (int32_t i = 0; i < g_nav.numNodes; i += 7)
    {
        auto const n = &g_nav.nodes[i];
        if (n->pos.z - n->ceilz < (160 << 8) || n->spacing < NAV_GRID * 2 || (n->flags & (NNF_WATER | NNF_UNDERWATER)))
            continue;
        for (int32_t a = 0; a < 2048; a += 256)
        {
            vec3_t  pos  = { n->pos.x, n->pos.y, n->pos.z - NAV_EYE_STAND };
            int16_t sect = n->sect;
            clipmove(&pos, &sect, sintable[(a + 512) & 2047] << 13, sintable[a & 2047] << 13, PLAYER_WALLDIST, PMINHEIGHT, PLAYER_STEP_HEIGHT, CLIPMASK0);
            int32_t const run = ldist(&pos, &n->pos);
            int32_t const fz  = (sect >= 0) ? getflorzofslope(sect, pos.x, pos.y) : 0;
            if (sect >= 0 && klabs(fz - n->pos.z) < 256 && run > bestRun)
                bestRun = run, bestNode = i, bestAng = a;
        }
    }

    if (bestNode >= 0)
    {
        auto const n = &g_nav.nodes[bestNode];
        base.pos     = { n->pos.x, n->pos.y, n->pos.z - NAV_EYE_STAND };
        base.sect    = n->sect;
        OSD_Printf("physics: measuring at node %d (sector %d), %d units of open floor\n", bestNode, n->sect, bestRun);
    }

    int32_t const ang  = bestAng;
    int32_t const dirX = sintable[(ang + 512) & 2047], dirY = sintable[ang & 2047];

    auto runInput = [&](uint32_t bits)
    {
        BotSimInput in;
        in.fvel = mulscale14(2880, dirX);
        in.svel = mulscale14(2880, dirY);
        in.bits = bits;
        return in;
    };

    // 1. Run acceleration and top speed.
    {
        BotSimState st        = base;
        int32_t     ticksTo90 = -1, lastStep = 0;
        for (int t = 0; t < 40; t++)
        {
            vec3_t const old = st.pos;
            BotSimInput  in  = runInput(0);
            BotSim_Step(&st, &in);
            lastStep = max(lastStep, ksqrt((uint32_t)((st.pos.x - old.x) * (st.pos.x - old.x) + (st.pos.y - old.y) * (st.pos.y - old.y))));
            if (ticksTo90 < 0 && lastStep * 10 >= 176 * 9)
                ticksTo90 = t + 1;
        }
        OSD_Printf("physics: run top speed %d units/tick (%d u/s), ~90%% after %d ticks\n", lastStep, lastStep * REALGAMETICSPERSEC, ticksTo90);
    }

    // 2. Crouch speed.
    {
        BotSimState st       = base;
        int32_t     lastStep = 0;
        for (int t = 0; t < 40; t++)
        {
            vec3_t const old = st.pos;
            BotSimInput  in  = runInput(BIT(SK_CROUCH));
            BotSim_Step(&st, &in);
            if (t > 10)
                lastStep = ksqrt((uint32_t)((st.pos.x - old.x) * (st.pos.x - old.x) + (st.pos.y - old.y) * (st.pos.y - old.y)));
        }
        OSD_Printf("physics: crouch speed %d units/tick\n", lastStep);
    }

    // 3. Standing jump: peak eye rise and airtime.
    {
        BotSimState   st   = base;
        int32_t const z0   = st.pos.z;
        int32_t       peak = 0, air = 0;
        for (int t = 0; t < 60; t++)
        {
            BotSimInput in = { 0, 0, (uint32_t)(t < 30 ? BIT(SK_JUMP) : 0) };
            BotSim_Step(&st, &in);
            peak = max(peak, z0 - st.pos.z);
            if (!st.on_ground)
                air = t + 1;
            else if (t > 2)
                break;
        }
        OSD_Printf("physics: standing jump peak eye rise %d (%d<<8), airtime %d ticks\n", peak, peak >> 8, air);
    }

    // 4. Running jump: horizontal distance from takeoff to landing (flat ground).
    {
        BotSimState st = base;
        for (int t = 0; t < 30; t++)
        {
            BotSimInput in = runInput(0);
            BotSim_Step(&st, &in);
        }
        vec3_t const takeoff = st.pos;
        int32_t      air     = 0;
        for (int t = 0; t < 60; t++)
        {
            BotSimInput in = runInput(BIT(SK_JUMP));
            BotSim_Step(&st, &in);
            if (!st.on_ground)
                air = t + 1;
            else if (t > 2)
                break;
        }
        OSD_Printf("physics: running jump covers %d units in %d ticks\n", ldist(&takeoff, &st.pos), air);
    }

    // 5. Fall model.
    for (int32_t h = 64; h <= 1024; h <<= 1)
    {
        int32_t ticks, damage;
        BotNav_FallModel(h << 8, &ticks, &damage);
        OSD_Printf("physics: drop %4d<<8 -> %d ticks, damage %d\n", h, ticks, damage);
    }

    // 6. Jetpack: climb rate and takeoff.
    {
        BotSimState st  = base;
        st.jetpack_fuel = 1600;
        BotSim_ToggleJetpack(&st);
        int32_t const z0 = st.pos.z;
        for (int t = 0; t < 30; t++)
        {
            BotSimInput in = { 0, 0, (uint32_t)BIT(SK_JUMP) };
            BotSim_Step(&st, &in);
        }
        OSD_Printf("physics: jetpack climbs %d (%d<<8) in 30 ticks, fuel left %d\n", z0 - st.pos.z, (z0 - st.pos.z) >> 8, st.jetpack_fuel);
    }
}

static int osdcmd_bot_physics(osdcmdptr_t parm)
{
    int const pnum = (parm->numparms >= 1) ? Batol(parm->parms[0]) : myconnectindex;
    if ((unsigned)pnum >= (unsigned)ud.multimode || g_player[pnum].ps == NULL)
        return OSDCMD_SHOWHELP;
    BotDebug_MeasurePhysics(pnum);
    return OSDCMD_OK;
}

// Offline probe: replay a walk with the physics replica from any spot (eye
// position and sector, at rest) toward a point, printing every tick. For a
// place where bots push against a wall the graph says they can cross.
static int osdcmd_bot_simwalk(osdcmdptr_t parm)
{
    if (numplayers > 1)
    {
        OSD_Printf("bot_simwalk: offline only\n");
        return OSDCMD_OK;
    }
    if (parm->numparms < 6)
        return OSDCMD_SHOWHELP;
    BotSimState st;
    Bmemset(&st, 0, sizeof(st));
    st.pos         = { Batol(parm->parms[0]), Batol(parm->parms[1]), Batol(parm->parms[2]) };
    st.sect        = (int16_t)Batol(parm->parms[3]);
    st.runspeed    = g_playerFriction;
    st.on_ground   = 1;
    int32_t const tx = Batol(parm->parms[4]), ty = Batol(parm->parms[5]);
    int32_t const ticks = (parm->numparms >= 7) ? clamp(Batol(parm->parms[6]), 1, 300) : 30;
    // Optional: hold jump from one tick to another (a running jump).
    int32_t const jumpFrom = (parm->numparms >= 9) ? Batol(parm->parms[7]) : -1, jumpTo = (parm->numparms >= 9) ? Batol(parm->parms[8]) : -1;
    int32_t const jumpEvery = (parm->numparms >= 10) ? max((int32_t)Batol(parm->parms[9]), 1) : 0;  // ...and again every so many ticks.
    if ((unsigned)st.sect >= (unsigned)numsectors)
        return OSDCMD_SHOWHELP;
    for (int32_t t = 0; t < ticks; t++)
    {
        BotSimInput   in;
        int32_t const ex = tx - st.pos.x, ey = ty - st.pos.y;
        int32_t const ed = max(FindDistance2D(ex, ey), 1);
        in.fvel = (ed > 16) ? (int32_t)((int64_t)ex * 2880 / ed) : 0;
        in.svel = (ed > 16) ? (int32_t)((int64_t)ey * 2880 / ed) : 0;
        in.bits           = (t >= jumpFrom && (jumpEvery ? (t - jumpFrom) % jumpEvery : t - jumpFrom) <= jumpTo - jumpFrom) ? BIT(SK_JUMP) : 0;
        int32_t const ret = BotSim_Step(&st, &in);
        OSD_Printf("simwalk t %d: %d,%d,%d sect %d ground %d lotag %d ret %d vel %d,%d,%d\n", t, st.pos.x, st.pos.y, st.pos.z, st.sect, st.on_ground, st.lastLotag,
                   ret, st.vel.x, st.vel.y, st.vel.z);
        if (ret < 0)
            break;
    }
    return OSDCMD_OK;
}

int32_t bot_testGoalSect = -1;  // Offline test: every bot heads for this sector.

static int osdcmd_bot_goto(osdcmdptr_t parm)
{
    if (numplayers > 1)
    {
        OSD_Printf("bot_goto: offline test only\n");
        return OSDCMD_OK;
    }
    bot_testGoalSect = (parm->numparms >= 1) ? Batol(parm->parms[0]) : -1;
    OSD_Printf("bot_goto: bots head for sector %d\n", bot_testGoalSect);
    return OSDCMD_OK;
}

int32_t bot_seed = 0;  // Offline tests: shifts every bot's random seed (sweeps over several seeds).
int32_t bot_ab   = 0;  // Offline tests: 1 = odd-numbered bots fight with the baseline combat code (A/B strength test), 2 = all do.

// Observation only: one log line per bot, to tie a moment in a video (or a
// playtest note) to the bots' state. Bind it to a key: bind "F12" "bot_mark".
static int osdcmd_bot_mark(osdcmdptr_t parm)
{
    char note[128] = "";
    for (int i = 0, o = 0; i < parm->numparms && o < (int)sizeof(note) - 2; i++)
        o += Bsnprintf(note + o, sizeof(note) - o, "%s%s", i ? " " : "", parm->parms[i]);
    OSD_Printf("MARK tick %d map E%dL%d note \"%s\"\n", gameTick, ud.volume_number + 1, ud.level_number + 1, note);
    for (int i = 0; i < ud.multimode; i++)
    {
        auto const p = g_player[i].ps;
        if (!p || !g_player[i].isBot)
            continue;
        auto const bp  = &botPaths[i];
        auto const bot = &botAI[i];
        int32_t    node = -1, ltype = -1, lflags = 0, lsect = -1;
        if (bp->valid && bp->cur < bp->len)
            node = bp->wp[bp->cur].node, ltype = bp->wp[bp->cur].linkType, lflags = bp->wp[bp->cur].linkFlags, lsect = bp->wp[bp->cur].linkSect;
        OSD_Printf("MARK p%d %s pos %d %d %d sect %d hp %d dead %d | wp %d/%d node %d (sect %d) link %d flags %d lsect %d | goal %d %d %d goalnode %d sprite %d "
                   "| stalled %d stuck %d repaths %d detour %d blast %d\n",
                   i, g_player[i].user_name, p->pos.x, p->pos.y, p->pos.z, p->cursectnum, sprite[p->i].extra, p->dead_flag, bp->cur, bp->len, node,
                   node >= 0 ? g_nav.nodes[node].sect : -1, ltype, lflags, lsect, bot->goalPos.x, bot->goalPos.y, bot->goalPos.z, bp->goalNode, bot->goalSprite,
                   gameTick - bp->progressTick, bp->stuckEvents, bp->repaths, bp->detourSwitch, bp->blastSect);
    }
    return OSDCMD_OK;
}

// Watch mode (offline): the local player is a bot too, and the view can follow
// any player, by hand (bot_view next/prev/<player>) or by itself (bot_view
// auto 1: the killer of the player in view, or a bot in a fight). The view
// (screenpeek) and the map zoom are local display state; nothing here feeds
// back into the bots' decisions.
int32_t        bot_watch;
static int32_t viewAuto, viewSince, viewDeadSince = -1;

// Offline means both: no other players now, and no netgame to come. autoexec.cfg
// runs before a host's netgame is set up, while numplayers is still 1, and a
// slot marked as a bot then would be handed to the first client to join.
static bool BotDebug_Offline(void) { return numplayers < 2 && g_netMode == NET_OFFLINE; }

bool BotDebug_Watching(void) { return bot_watch && BotDebug_Offline(); }

static bool BotDebug_ViewValid(int32_t p) { return (unsigned)p < (unsigned)ud.multimode && g_player[p].ps && g_player[p].connected; }

static void BotDebug_SetView(int32_t p)
{
    if (!BotDebug_ViewValid(p))
        return;
    int32_t const zoom = g_player[screenpeek].ps ? g_player[screenpeek].ps->zoom : 768;
    screenpeek         = p;
    g_player[p].ps->zoom = zoom;
    g_restorePalette     = 1;
    viewSince            = gameTick;
    viewDeadSince        = -1;
}

static int32_t BotDebug_StepView(int32_t from, int32_t dir)
{
    for (int32_t k = 1; k <= ud.multimode; k++)
    {
        int32_t const p = (from + dir * k + ud.multimode * 2) % ud.multimode;
        if (BotDebug_ViewValid(p))
            return p;
    }
    return from;
}

// A bot that has an enemy in sight this second, starting after player `from`.
static int32_t BotDebug_FightingBot(int32_t from)
{
    for (int32_t k = 1; k <= ud.multimode; k++)
    {
        int32_t const p = (from + k) % ud.multimode;
        if (!BotDebug_ViewValid(p) || !g_player[p].isBot || sprite[g_player[p].ps->i].extra <= 0)
            continue;
        auto const bot = &botAI[p];
        int32_t const e = bot->goalPlayer;
        if (e != p && (unsigned)e < (unsigned)MAXPLAYERS && gameTick - bot->lastSeenTick[e] < REALGAMETICSPERSEC)
            return p;
    }
    return -1;
}

static void BotDebug_ViewTick(void)
{
    if (!BotDebug_Watching())
        return;

    // The local player plays as a bot: no auto aim, like the others.
    auto const me = g_player[myconnectindex].ps;
    me->auto_aim  = 0;

    if (!viewAuto || !BotDebug_ViewValid(screenpeek))
        return;

    auto const ps = g_player[screenpeek].ps;
    if (sprite[ps->i].extra <= 0)
    {
        if (viewDeadSince < 0)
            viewDeadSince = gameTick;
        else if (gameTick - viewDeadSince > REALGAMETICSPERSEC * 3 / 2)
        {
            int32_t const killer = ps->frag_ps;
            BotDebug_SetView(killer != screenpeek && BotDebug_ViewValid(killer) ? killer : BotDebug_StepView(screenpeek, 1));
        }
        return;
    }
    viewDeadSince = -1;

    // Nothing happening here for a while (the first fighting bot counted from
    // the one in view is someone else): cut to a fight elsewhere.
    if (gameTick - viewSince > REALGAMETICSPERSEC * 12 && BotDebug_FightingBot(screenpeek - 1) != screenpeek)
    {
        int32_t const p = BotDebug_FightingBot(screenpeek);
        if (p >= 0)
            BotDebug_SetView(p);
        else if (gameTick - viewSince > REALGAMETICSPERSEC * 30)
            BotDebug_SetView(BotDebug_StepView(screenpeek, 1));
    }
}

static int osdcmd_bot_watch(osdcmdptr_t parm)
{
    if (!BotDebug_Offline())
    {
        OSD_Printf("bot_watch: offline only\n");
        return OSDCMD_OK;
    }
    if (parm->numparms != 1)
        return OSDCMD_SHOWHELP;

    bot_watch     = Batol(parm->parms[0]) != 0;
    auto const me = &g_player[myconnectindex];
    me->isBot     = bot_watch;
    if (bot_watch)
    {
        // At map load DukeBot_ResetAll activates it; mid-match, now.
        if ((ud.gm & MODE_GAME) && g_nav.built)
            DukeBot_Activate(myconnectindex);
    }
    else
    {
        botAI[myconnectindex].active = 0;
        Bstrncpyz(me->user_name, szPlayerName, sizeof(me->user_name));
        if (me->ps)
            me->ps->auto_aim = ud.config.AutoAim;  // Watching turned it off.
        BotDebug_SetView(myconnectindex);
    }
    return OSDCMD_OK;
}

static int osdcmd_bot_view(osdcmdptr_t parm)
{
    if (!BotDebug_Offline())
    {
        OSD_Printf("bot_view: offline only\n");
        return OSDCMD_OK;
    }
    if (parm->numparms < 1)
        return OSDCMD_SHOWHELP;

    char const *const a = parm->parms[0];
    if (!Bstrcasecmp(a, "next") || !Bstrcasecmp(a, "prev"))
        BotDebug_SetView(BotDebug_StepView(screenpeek, a[0] == 'n' || a[0] == 'N' ? 1 : -1));
    else if (!Bstrcasecmp(a, "auto") && parm->numparms > 1)
        viewAuto = Batol(parm->parms[1]) != 0, viewSince = gameTick;
    else if (!Bstrcasecmp(a, "map") && parm->numparms > 1)
    {
        ud.overhead_on = clamp(Batol(parm->parms[1]), 0, 2);
        if (ud.overhead_on)
            ud.last_overhead = ud.overhead_on;
        G_UpdateScreenArea();
    }
    else if (!Bstrcasecmp(a, "zoom") && parm->numparms > 1)
    {
        auto const ps = g_player[screenpeek].ps;
        // Like the +/- keys on the map: a step of 1/64 of the zoom per unit.
        ps->zoom = clamp(ps->zoom + mulscale6(Batol(parm->parms[1]), max<int32_t>(ps->zoom, 256)), 48, 2048);
    }
    else if (isdigit(a[0]))
        BotDebug_SetView(Batol(a));
    else
        return OSDCMD_SHOWHELP;
    return OSDCMD_OK;
}

static int osdcmd_bot_give_jetpack(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);
    if (numplayers > 1)
    {
        OSD_Printf("bot_give_jetpack: offline test cheat only\n");
        return OSDCMD_OK;
    }
    giveJetpackPending = 1;
    return OSDCMD_OK;
}

void BotDebug_RegisterCommands(void)
{
    OSD_RegisterFunction("bot_give_jetpack", "bot_give_jetpack: (offline test cheat) give every bot a full jetpack", osdcmd_bot_give_jetpack);
    OSD_RegisterFunction("bot_goto", "bot_goto <sector|-1>: (offline test) every bot heads for this sector instead of its own goals", osdcmd_bot_goto);
    OSD_RegisterFunction(
    "bot_simwalk",
    "bot_simwalk <x> <y> <eyez> <sect> <tx> <ty> [ticks [jumpFrom jumpTo [every]]]: replay a walk with the physics replica, printing each tick (offline probe)",
    osdcmd_bot_simwalk);
    OSD_RegisterFunction("bot_physics", "bot_physics [player]: measure jump/run/fall/jetpack physics with BotSim from a player's position", osdcmd_bot_physics);
    static osdcvardata_t cvar_bot_debug = { "bot_debug", "bot_debug: bot debug output level (0-3)", (void *)&bot_debug, CVAR_INT, 0, 3 };
    OSD_RegisterCvar(&cvar_bot_debug, osdcmd_cvar_set);
    OSD_RegisterFunction("bot_at", "bot_at <tick> <command...>: (offline tests) run a console command at a game tick (the count restarts at each map)", osdcmd_bot_at);
    OSD_RegisterFunction("bot_clip", "bot_clip <fromTick> <toTick> <player> <name>: (offline) save that stretch from the player's eyes to clip_<name>.rgb (raw RGB frames, one per tick)", osdcmd_bot_clip);
    OSD_RegisterFunction("bot_watch", "bot_watch <0|1>: (offline) 1 = the local player is a bot too (watch the bots play); 0 = take over", osdcmd_bot_watch);
    OSD_RegisterFunction("bot_view", "bot_view next|prev|<player> | auto <0|1> | map <0-2> | zoom <steps>: (offline) whose view to show, the map mode and zoom", osdcmd_bot_view);
    OSD_RegisterFunction("bot_mark", "bot_mark [note]: log every bot's position, path and goal (to match a video or note to the log)", osdcmd_bot_mark);
    static osdcvardata_t cvar_bot_seed
    = { "bot_seed", "bot_seed: offline tests only, shifts every bot's random seed (set before the map loads)", (void *)&bot_seed, CVAR_INT | CVAR_NOSAVE, 0, 65535 };
    OSD_RegisterCvar(&cvar_bot_seed, osdcmd_cvar_set);
    static osdcvardata_t cvar_bot_ab
    = { "bot_ab", "bot_ab: offline tests only, 1 = odd-numbered bots use the baseline combat code (A/B strength test), 2 = all do", (void *)&bot_ab, CVAR_INT | CVAR_NOSAVE, 0, 2 };
    OSD_RegisterCvar(&cvar_bot_ab, osdcmd_cvar_set);
    static osdcvardata_t cvar_bot_turbo
    = { "bot_turbo", "bot_turbo: offline only, extra game ticks per frame for fast headless tests", (void *)&bot_turbo, CVAR_INT, 0, 64 };
    OSD_RegisterCvar(&cvar_bot_turbo, osdcmd_cvar_set);

    OSD_RegisterFunction("bot_navtest", "bot_navtest <ticks> [file]: run ticks, write JSON bot report, then quit", osdcmd_bot_navtest);
    OSD_RegisterFunction("bot_simtest", "bot_simtest <0|1>: validate BotSim against the engine each tick", osdcmd_bot_simtest);
    OSD_RegisterFunction("bot_trace", "bot_trace <player|-1> [file]: write a per-tick CSV trace of a player", osdcmd_bot_trace);
    OSD_RegisterFunction("bot_stats", "bot_stats: print bot navigation metrics", osdcmd_bot_stats);

    BotNav_RegisterCommands();
    BotPath_RegisterCommands();
}
