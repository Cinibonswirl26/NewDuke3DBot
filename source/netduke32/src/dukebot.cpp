//-------------------------------------------------------------------------
/*
Copyright (C) 1996, 2003 - 3D Realms Entertainment
Copyright (C) 2000, 2003 - Matt Saettler (EDuke Enhancements)
Copyright (C) 2004, 2007 - EDuke32 developers
Copyright (C) 2022, 2023 - Jordon Moss (Aka. StrikerTheHedgefox)

This file is part of EDuke32 / NetDuke32

EDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/
//-------------------------------------------------------------------------

#include "duke3d.h"
#include "dukebot.h"
#include "bot_combat.h"
#include "bot_debug.h"
#include "dnames.h"

DukeBotAI_t botAI[MAXPLAYERS];
int32_t     botNameSeed;
//input_t botInput[MAXPLAYERS];

// Keep these 10 chars or under.
const char *bot_names[] = {
    "Bweebol",   "Chubbs",    "DickKikem", "Balzac",    "2Phat",     "Dookie",    "Manhandlr", "MurderBot", "Lo Wang",   "Caleb",     "Bombshell", "Scrotal",
    "Arnie",     "Termin8r",  "SteelBalz", "BotMcBot",  "Aimbot",    "DodgyMF",   "Devast8r",  "Overlord",  "Cycloid",   "Lenoman",   "BotHausen", "CrazyJoe",
    "BoSchitt",  "Duke4.bot", "AliensSuk", "Protozoid", "Sgt.Farts", "LigmaBot",  "Zuckerbrg", "BogosBint", "Dr.Proton", "Rigelatin", "Deez Nuts", "GrsyMagic",
    "Aniki",     "Darkholme", "Ricardo",   "Gachi",     "CV-96",     "DEADBEEF",  "DukeBurgr", "Mr. Ass",   "SukItDown", "FISTOSHIT", "Trash Man", "DethKlok",
    "Pickles",   "Skwisgaar", "Wartooth",  "MurdrFace", "Explosion", "X2P1158",   "HAL 9000",  "DNCASHMAN", "Zilla",     "Chernobog", "Cerberus",  "PIZOFCHET",
    "Dreemurr",  "Homer",     "Liztroop",  "Enforcer",  "Pigcop",    "MaknBacon", "IcedPenis", "Bazinga",   "Tile 2200", "Dylan",     "Taradino",  "Lorelei",
    "Thi",       "Doug",      "Ian",       "El Oscuro", "Yogi",      "Yuri",      "Vinny",     "Ringo",     "Hank",      "Quintin",   "Orion",     "Phobos",
    "Electric6", "Carnage",   "Marvin",    "P. Dood",   "Covfefe",   "Gorefield", "Zardoz",    "SEENINE",   "OOZFILTER", "Meat",      "Sponge",    "Pretzel",
    "Booti",     "Capussi",   "Scoot",     "Fromage",   "DankyKang", "Wicket",    "HeThicc",   "V-Dub",     "Robotnik",  "WollSmoth", "AAAAAAAAA", "PlzHelpMe",
    "Dio",       "VargFren",  "Pantherk",  "Luigo",     "JankOClok", "CancrMaus", "H4MMER",    "Gideon",    "BOTYOT",    "DUKEYOT",   "ABADBABE",  "BEEFBABE",
    "DEADC0DE",  "DEFEC8ED",  "D0D0CACA",  "1337C0D3",  "Heskel",    "Bort",      "Kirk",      "Picard",    "Gnorts",    "FatComm&r", "NEWBEAST",  "BATTLORD",
};

// This matrix is used to determine how far a dukebot will engage another player
// based on what weapon they're carrying, and what weapon their opponent is using.
static int32_t fdmatrix[MAX_WEAPONS][MAX_WEAPONS] = {
    //KNEE PIST SHOT CHAIN RPG PIPE SHRI DEVI TRIP FREE HAND EXPA <- ENEMY v US
    { 128, -1, -1, -1, 128, -1, -1, -1, 128, -1, 128, -1 },                      //KNEE
    { 1024, 1024, 1024, 1024, 2560, 128, 2560, 2560, 1024, 2560, 2560, 2560 },   //PIST
    { 512, 512, 512, 512, 2560, 128, 2560, 2560, 1024, 2560, 2560, 2560 },       //SHOT
    { 512, 512, 512, 512, 2560, 128, 2560, 2560, 1024, 2560, 2560, 2560 },       //CHAIN
    { 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560 },  //RPG
    { 512, 512, 512, 512, 2048, 512, 2560, 2560, 512, 2560, 2560, 2560 },        //PIPE
    { 128, 128, 128, 128, 2560, 128, 2560, 2560, 128, 128, 128, 128 },           //SHRI
    { 1536, 1536, 1536, 1536, 2560, 1536, 1536, 1536, 1536, 1536, 1536, 1536 },  //DEVI
    { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 },                          //TRIP
    { 128, 128, 128, 128, 2560, 128, 2560, 2560, 128, 128, 128, 128 },           //FREE
    { 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560 },  //HAND
    { 128, 128, 128, 128, 2560, 128, 2560, 2560, 128, 128, 128, 128 }            //EXPA
};

static bool DukeBot_CanSee(vec3_t *pos1, int16_t sect1, vec3_t *pos2, int16_t sect2)
{
    return (cansee(pos1->x, pos1->y, pos1->z, sect1, pos2->x, pos2->y, pos2->z, sect2, CSTAT_WALL_1WAY | CSTAT_WALL_BLOCK_HITSCAN)
            || cansee(pos1->x, pos1->y, pos1->z - (24 << 8), sect1, pos2->x, pos2->y, pos2->z - (24 << 8), sect2, CSTAT_WALL_1WAY | CSTAT_WALL_BLOCK_HITSCAN)
            || cansee(pos1->x, pos1->y, pos1->z - (48 << 8), sect1, pos2->x, pos2->y, pos2->z - (48 << 8), sect2, CSTAT_WALL_1WAY | CSTAT_WALL_BLOCK_HITSCAN));
}

static int32_t weapScore[MAX_WEAPONS][2] = {
    // Weapon, Ammo
    { 0, 0 },    { 20, 10 },  // PISTOL_WEAPON
    { 120, 25 },              // SHOTGUN_WEAPON
    { 120, 25 },              // CHAINGUN_WEAPON (more damage per tick than the shotgun)
    { 200, 50 },              // RPG_WEAPON
    { 60, 30 },               // HANDBOMB_WEAPON
    { 80, 10 },               // SHRINKER_WEAPON
    { 150, 25 },              // DEVISTATOR_WEAPON
    { 50, 10 },               // TRIPBOMB_WEAPON
    { 80, 15 },               // FREEZE_WEAPON (as much damage per tick as the RPG)
    { 0, 0 },                 // HANDREMOTE_WEAPON
    { 200, 50 },              // GROW_WEAPON
};

// The guns a bot fights with rather than the pistol: not bombs, mines or the
// shrinker (which only shrinks).
static inline bool DukeBot_IsFightingGun(int32_t w)
{
    return w == SHOTGUN_WEAPON || w == CHAINGUN_WEAPON || w == RPG_WEAPON || w == DEVISTATOR_WEAPON || w == FREEZE_WEAPON || w == GROW_WEAPON;
}

// Has a fighting gun with ammo. A bot respawns with the pistol alone and lives
// about 11 s, most of it with the pistol in hand.
static bool DukeBot_Armed(DukePlayer_t const *p)
{
    for (int32_t w = 0; w < MAX_WEAPONS; w++)
        if (DukeBot_IsFightingGun(w) && p->gotweapon[w] && p->ammo_amount[w] > 0)
            return true;
    return false;
}

// The fighting gun a pickup arms a bot with (the gun, or ammo for one it
// has), or -1.
static int32_t DukeBot_ItemGun(DukePlayer_t const *p, int32_t spriteNum)
{
    int32_t w    = -1;
    bool    ammo = false;
    switch (tileGetMapping(sprite[spriteNum].picnum))
    {
        case SHOTGUNSPRITE__: w = SHOTGUN_WEAPON; break;
        case CHAINGUNSPRITE__: w = CHAINGUN_WEAPON; break;
        case RPGSPRITE__: w = RPG_WEAPON; break;
        case DEVISTATORSPRITE__: w = DEVISTATOR_WEAPON; break;
        case FREEZESPRITE__: w = FREEZE_WEAPON; break;
        case SHOTGUNAMMO__: w = SHOTGUN_WEAPON, ammo = true; break;
        case BATTERYAMMO__: w = CHAINGUN_WEAPON, ammo = true; break;
        case RPGAMMO__: w = RPG_WEAPON, ammo = true; break;
        case DEVISTATORAMMO__: w = DEVISTATOR_WEAPON, ammo = true; break;
        case FREEZEAMMO__: w = FREEZE_WEAPON, ammo = true; break;
        case GROWAMMO__: w = GROW_WEAPON, ammo = true; break;
    }
    return (w < 0 || (ammo && !p->gotweapon[w])) ? -1 : w;
}

static int32_t DukeBot_GetWeaponScore(int32_t pNum, int32_t spriteNum, int32_t weapon, bool ammo_only)
{
    auto const p = g_player[pNum].ps;

    if (ammo_only)
        return (p->ammo_amount[weapon] < p->max_ammo_amount[weapon]) ? weapScore[weapon][1] : 0;

    // Weapon stay on, we got this weapon, and it's map-spawned? Ignore.
    if (GTFLAGS(GAMETYPE_WEAPSTAY) && p->gotweapon[weapon] && (actor[spriteNum].htpicnum == sprite[spriteNum].picnum))
        return 0;

    if (p->gotweapon[weapon] && (p->ammo_amount[weapon] >= p->max_ammo_amount[weapon]))
        return 0;

    // If we have the weapon, treat it like ammo. If not, prioritize higher.
    return (p->gotweapon[weapon]) ? weapScore[weapon][1] : weapScore[weapon][0];
}

// Determines the priority of pickups for a bot.
static int DukeBot_GetSpriteScore(int pNum, int32_t spriteNum)
{
    auto const p     = g_player[pNum].ps;
    int32_t    score = 0;

    switch (tileGetMapping(sprite[spriteNum].picnum))
    {
        case FIRSTGUNSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, PISTOL_WEAPON, false); break;
        case RPGSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, RPG_WEAPON, false); break;
        case FREEZESPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, FREEZE_WEAPON, false); break;
        case SHRINKERSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, SHRINKER_WEAPON, false); break;
        case HEAVYHBOMB__: score = DukeBot_GetWeaponScore(pNum, spriteNum, HANDBOMB_WEAPON, false); break;
        case CHAINGUNSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, CHAINGUN_WEAPON, false); break;
        case TRIPBOMBSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, TRIPBOMB_WEAPON, false); break;
        case SHOTGUNSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, SHOTGUN_WEAPON, false); break;
        case DEVISTATORSPRITE__: score = DukeBot_GetWeaponScore(pNum, spriteNum, DEVISTATOR_WEAPON, false); break;

        case FREEZEAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, FREEZE_WEAPON, true); break;
        case AMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, PISTOL_WEAPON, true); break;
        case BATTERYAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, CHAINGUN_WEAPON, true); break;
        case DEVISTATORAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, DEVISTATOR_WEAPON, true); break;
        case RPGAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, RPG_WEAPON, true); break;
        case CRYSTALAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, SHRINKER_WEAPON, true); break;
        case GROWAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, GROW_WEAPON, true); break;
        case HBOMBAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, HANDBOMB_WEAPON, true); break;
        case SHOTGUNAMMO__: score = DukeBot_GetWeaponScore(pNum, spriteNum, SHOTGUN_WEAPON, true); break;

        case COLA__:
            if (sprite[p->i].extra < 50)
                score = 20;
            else if (sprite[p->i].extra < p->max_player_health)
                score = 10;
            break;
        case SIXPAK__:
            if (sprite[p->i].extra < 50)
                score = 60;
            else if (sprite[p->i].extra < p->max_player_health)
                score = 30;
            break;
        case FIRSTAID__:
            if (p->inv_amount[GET_FIRSTAID] < p->max_player_health)
                score = 100;
            break;
        case SHIELD__:
            if (p->inv_amount[GET_SHIELD] < p->max_shield_amount)
                score = 50;
            break;
        case STEROIDS__:
            if (p->inv_amount[GET_STEROIDS] < 400)
                score = 30;
            break;
        case AIRTANK__:
            if (p->inv_amount[GET_SCUBA] < 6400)
                score = 30;
            break;
        case JETPACK__:
            if (p->inv_amount[GET_JETPACK] < 1600)
                score = 100;
            break;
        case HEATSENSOR__:
            if (p->inv_amount[GET_HEATS] < 1200)
                score = 5;
            break;
        case ACCESSCARD__: score = 1; break;
        case BOOTS__:
            if (p->inv_amount[GET_BOOTS] < 200)
                score = 15;
            break;
        case ATOMICHEALTH__:
            if (sprite[p->i].extra < 50)
                score = 100;
            else if (sprite[p->i].extra < p->max_player_health << 1)
                score = 50;
            break;
        case HOLODUKE__:
            if (p->inv_amount[GET_HOLODUKE] < 2400)
                score = 5;
            break;
            // (The original code went to stand at a green respawn marker. A
            // taken thing worth waiting for is waited for by its own sprite, see
            // DukeBot_RespawnSlack; a marker is never taken, so a bot with
            // nothing better in reach stood at one until it gave up: E2L1's
            // start corridor, an atomic health 64 units from a wall.)
    }

    return X_OnEventWithReturn(EVENT_BOTGETSPRITESCORE, spriteNum, pNum, score);
}

static bool DukeBot_IsSpriteValid(int32_t spriteNum)
{
    auto const spr = &sprite[spriteNum];
    if ((uint32_t)spriteNum >= MAXSPRITES)
        return false;

    return !((spr->xrepeat <= 0) || (spr->yrepeat <= 0) || ((spr->cstat & 32768) == 32768) || (spr->statnum == MAXSTATUS));
}

static int32_t DukeBot_GetDistWithDummy(int32_t playerNum, vec3_t *pos)
{
    auto const p    = g_player[playerNum].ps;
    auto       pSpr = &sprite[p->i];

    int32_t dist1 = dist(&pSpr->xyz, pos);

    if (p->dummyplayersprite != -1)
    {
        pSpr          = &sprite[p->dummyplayersprite];
        int32_t dist2 = dist(&pSpr->xyz, pos);
        if (dist2 < dist1)
            return dist2;
    }

    return dist1;
}

// When each bot was last in each sector (0 = never): patrols go where a bot
// has not been for the longest time.
static int32_t botVisit[MAXPLAYERS][MAXSECTORS];

#define BOT_HUNT_MEMORY (5 * REALGAMETICSPERSEC)   // Hunt players seen this recently...
#define BOT_PATROL_TIME (20 * REALGAMETICSPERSEC)  // ...otherwise patrol; new spot after this long.

// Bots take turns between collecting pickups and exploring: while exploring
// they go to the place they have not seen for the longest (far ones too,
// behind doors and switches) and only stop for pickups when hurt.
#define BOT_COLLECT_TIME (30 * REALGAMETICSPERSEC)
#define BOT_EXPLORE_TIME (15 * REALGAMETICSPERSEC)

// A new route bias for a new life (BotPath_NewLife), from the bot's own seed.
// Two draws in two statements: their order in one expression is up to the
// compiler, and peers built with different compilers must agree.
static void DukeBot_NewRoute(int32_t playerNum)
{
    auto const     bot = &botAI[playerNum];
    uint32_t const hi  = (uint32_t)seed_krand(&bot->rand);
    uint32_t const lo  = (uint32_t)seed_krand(&bot->rand);
    BotPath_NewLife(playerNum, (hi << 16) ^ lo);
}

static void DukeBot_Init(int32_t playerNum)
{
    auto const bot = &botAI[playerNum];

    bot->goalPlayer      = playerNum;
    bot->goalSprite      = -1;
    bot->goalSpriteScore = 0;
    bot->lastGoalSprite  = -1;
    bot->roamNode        = -1;
    bot->roamUntil       = 0;

    bot->moveCount = bot->cycleCount = 0;

    bot->seekSpriteCooldown = bot->seekSpriteFailCount = 0;
    bot->statSeeTicks = bot->statFireTicks = 0;
    bot->waterSubmergeTime                             = 0;

    // bot_seed is a per-client cvar: offline tests only, never in a netgame.
    bot->rand = 1996 + playerNum + ((numplayers < 2) ? bot_seed * MAXPLAYERS : 0);

    bot->goalPos     = g_player[playerNum].ps->pos;
    bot->patrolUntil   = 0;
    bot->confinedUntil = 0;
    bot->shutIn        = 0;
    bot->roamFailNext  = 0;
    for (int32_t k = 0; k < ARRAY_SSIZE(bot->roamFailSect); k++) bot->roamFailSect[k] = -1, bot->roamFailUntil[k] = 0;
    bot->noTakeNext = 0;
    for (int32_t k = 0; k < ARRAY_SSIZE(bot->noTakeSprite); k++) bot->noTakeSprite[k] = -1, bot->noTakePic[k] = -1, bot->noTakeUntil[k] = 0;
    // Stagger the phases so bots don't all explore at once.
    bot->exploreUntil = 0;
    bot->phaseUntil   = gameTick + 10 * REALGAMETICSPERSEC + (playerNum * 4 * REALGAMETICSPERSEC) % BOT_COLLECT_TIME;
    for (int32_t ALL_PLAYERS(i))
    {
        bot->lastSeenPlayerPos[i] = g_player[i].ps->pos;
        bot->lastSeenTick[i]      = INT32_MIN / 2;
        bot->lastSeenSect[i]      = -1;
    }
    Bmemset(botVisit[playerNum], 0, sizeof(botVisit[playerNum]));

    BotPath_Reset(playerNum);
    DukeBot_NewRoute(playerNum);
    BotCombat_Reset(playerNum);
}

// Per player: when and where they stood when a bot last set out to open a
// lock that shut them in (DukeBot_ChoosePatrol). 0: never. The same on every
// peer: written only in the bots' tick, reset at map load.
static int32_t botFetchTick[MAXPLAYERS];
static vec2_t  botFetchPos[MAXPLAYERS];

void DukeBot_Activate(int32_t playerNum)
{
    auto const bot = &botAI[playerNum];
    if (bot->active || !g_player[playerNum].isBot)
        return;

    DukeBot_Init(playerNum);

    snprintf(g_player[playerNum].user_name, sizeof(g_player[0].user_name), "*%s", bot_names[(seed_krand(&botNameSeed) + playerNum) % ARRAY_SIZE(bot_names)]);

    bot->active = 1;
}

void DukeBot_ResetAll()
{
    BotPath_ResetAll();
    BotCombat_ResetAll();
    Bmemset(botFetchTick, 0, sizeof(botFetchTick));

    for (int32_t ALL_PLAYERS(playerNum))
    {
        DukeBotAI_t *bot = &botAI[playerNum];
        if (!g_player[playerNum].isBot)
            continue;

        if (bot->active)
            DukeBot_Init(playerNum);
        else if (ud.playerai)
            DukeBot_Activate(playerNum);
    }
}

// Ticks until a picked-up item respawns, read from the respawn marker sitting
// on it (the same red/yellow/green marker human players watch), or -1.
static int32_t DukeBot_ItemRespawnTicks(int32_t spriteNum)
{
    auto const spr = &sprite[spriteNum];
    if (!(spr->cstat & 32768) || spr->statnum == MAXSTATUS)
        return -1;

    for (int32_t i = headspritesect[spr->sectnum]; i >= 0; i = nextspritesect[i])
    {
        switch (tileGetMapping(sprite[i].picnum))
        {
            case RESPAWNMARKERRED__:
            case RESPAWNMARKERYELLOW__:
            case RESPAWNMARKERGREEN__:
                if (klabs(sprite[i].x - spr->x) < 64 && klabs(sprite[i].y - spr->y) < 64)
                    return max(g_itemRespawnTime - actor[i].t_data[0], 0);
        }
    }
    return -1;
}

// How long a bot will stand on a taken item's spot waiting for it (ticks).
static inline int32_t DukeBot_RespawnSlack(int32_t score)
{
    return (score >= 100 ? 6 : 3) * REALGAMETICSPERSEC;
}

static bool DukeBot_IsGoalItemValid(int32_t spriteNum)
{
    return DukeBot_IsSpriteValid(spriteNum) || DukeBot_ItemRespawnTicks(spriteNum) >= 0;
}

static int32_t DukeBot_ChoosePatrol(int snum);
static inline bool DukeBot_Exploring(DukeBotAI_t const *bot);

// How long (seconds, capped) a bot has not been in a sector: patrols and the
// novelty bonus for items use it.
static inline int32_t DukeBot_StaleSeconds(int snum, int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return 0;
    int32_t const seen = botVisit[snum][sect];
    return seen ? min((gameTick - seen) / REALGAMETICSPERSEC, 180) : 240;
}

// Pick the pickup worth the most per tick of travel, using real path costs
// from a Dijkstra cost field (falls back to straight-line distance). Going
// somewhere we have not been for a while competes with the pickups.
static void DukeBot_ChooseItem(int snum)
{
    auto const bot = &botAI[snum];

    bool const haveField = BotPath_CostField(snum, BOTPATH_MAXEXPAND / 2);
    bool const exploring = DukeBot_Exploring(bot);
    bool const armed     = DukeBot_Armed(g_player[snum].ps);

    static int32_t const stat_list[] = { STAT_ACTOR, STAT_ZOMBIEACTOR };
    int32_t              bestSprite = -1, bestUtility = 0, bestScore = 0;

    for (int32_t i = 0; i < (int32_t)ARRAY_SIZE(stat_list); i++)
    {
        int32_t spriteNum;
        for (SPRITES_OF(stat_list[i], spriteNum))
        {
            auto spr = &sprite[spriteNum];
            if (spriteNum == bot->lastGoalSprite)
                continue;
            bool noTake = false;
            for (int32_t k = 0; k < ARRAY_SSIZE(bot->noTakeSprite); k++)
                noTake |= bot->noTakeSprite[k] == spriteNum && bot->noTakePic[k] == spr->picnum && gameTick < bot->noTakeUntil[k];
            if (noTake)
                continue;

            // Respawning items count too, if they come back about when we would get there.
            int32_t const respawn = DukeBot_ItemRespawnTicks(spriteNum);
            if (respawn < 0 && !DukeBot_IsSpriteValid(spriteNum))
                continue;
            if (respawn > 20 * REALGAMETICSPERSEC)
                continue;

            int32_t const baseScore = DukeBot_GetSpriteScore(snum, spriteNum);
            if (baseScore <= 0)
                continue;
            // Novelty: pickups in places we have not been lately are worth a
            // detour; pickups in secret areas (often the good weapons) more so.
            // With the pistol alone, a gun comes first (a player's first
            // move after a respawn).
            // Only a gun that is there now: one just taken would have every
            // freshly spawned bot wait on its spot.
            bool const    gearUp = !armed && respawn <= 0 && DukeBot_ItemGun(g_player[snum].ps, spriteNum) >= 0;
            int32_t const score  = baseScore + min(DukeBot_StaleSeconds(snum, spr->sectnum) / 6, 20)
                                  + (BotNav_IsSecretArea(spr->sectnum) ? min(baseScore, 40) : 0) + (gearUp ? 150 : 0);

            int32_t cost;
            if (haveField)
            {
                int32_t const node = BotNav_ItemNode(&spr->xyz, spr->sectnum);
                cost               = (node >= 0) ? BotPath_CostToNode(node) : -1;
                if (cost < 0)
                    continue;  // Unreachable (or too far to matter).
            }
            else
                cost = (DukeBot_GetDistWithDummy(snum, &spr->xyz) * NAV_COST_SCALE) / NAV_RUNSPEED;

            // Waiting for a respawn costs time too, and a bot standing on the spot
            // is an easy target doing nothing: a taken item counts only if it is
            // back about when we get there (a little longer for the big ones).
            if (respawn > 0)
            {
                if (respawn * NAV_COST_SCALE > cost + DukeBot_RespawnSlack(baseScore) * NAV_COST_SCALE)
                    continue;
                cost = max(cost, respawn * NAV_COST_SCALE);
            }

            // Exploring: only what is close, valuable, or needed to survive.
            if (exploring && !gearUp && cost > 2 * REALGAMETICSPERSEC * NAV_COST_SCALE && baseScore < 50 && sprite[g_player[snum].ps->i].extra >= 40)
                continue;

            // Value per unit of travel time; the constant favours nearby small items less.
            int32_t const utility = (score << 12) / (cost + 8 * NAV_COST_SCALE);

            if (utility > bestUtility)
            {
                bestUtility = utility;
                bestSprite  = spriteNum;
                bestScore   = score;
            }
        }
    }

    // Patrol option: keep the spot we are heading to, or pick a new one.
    if (bot->goalSprite == -1)
    {
        if (gameTick >= bot->patrolUntil)
        {
            bot->roamNode    = DukeBot_ChoosePatrol(snum);
            bot->patrolUntil = gameTick + (bot->shutIn ? 5 * REALGAMETICSPERSEC : BOT_PATROL_TIME);
        }
        if (bot->roamNode >= 0)
        {
            auto const    n    = &g_nav.nodes[bot->roamNode];
            // Beyond the cost field's reach: estimate from the straight-line distance.
            int32_t cost = haveField ? BotPath_CostToNode(bot->roamNode) : -1;
            if (cost < 0)
                cost = (ldist(&sprite[g_player[snum].ps->i].xyz, &n->pos) * 3 / 2 * NAV_COST_SCALE) / NAV_RUNSPEED;
            if (cost >= 0)
            {
                int32_t const patrolScore   = min(DukeBot_StaleSeconds(snum, n->sect), 120) / 3;
                int32_t const patrolUtility = (patrolScore << 12) / (cost + 8 * NAV_COST_SCALE);
                // An item has to clearly beat the patrol we are on.
                if (patrolUtility * 3 / 2 >= bestUtility)
                    bestSprite = -1;
            }
        }
    }

    if (bestSprite != -1 && (bot->goalSprite == -1 || bestScore >= bot->goalSpriteScore || bot->seekSpriteFailCount > BOT_SEEK_LOOKFORBETTER))
    {
#if BOT_DEBUG == 1
        OSD_Printf("^06DukeBot %d (%s)^15: Going for sprite %d (score %d).\n", snum, g_player[snum].user_name, bestSprite, bestScore);
#endif
        if (bot->goalSprite != bestSprite)
            bot->seekSpriteFailCount = 0;
        bot->goalSprite      = bestSprite;
        bot->goalSpriteScore = bestScore;
    }

    bot->seekSpriteCooldown = 30;
}

static void DukeBot_SawPlayer(DukeBotAI_t *bot, int32_t other)
{
    auto const spr            = &sprite[g_player[other].ps->i];
    bot->lastSeenPlayerPos[other] = spr->xyz;
    bot->lastSeenSect[other]      = spr->sectnum;
    bot->lastSeenTick[other]      = gameTick;
}

// A place to patrol: of a handful of random spots, the one we have not been
// to for the longest, discounted by how far away it is.
static inline bool DukeBot_Exploring(DukeBotAI_t const *bot)
{
    return gameTick < bot->exploreUntil;
}

static int32_t DukeBot_ChoosePatrol(int snum)
{
    auto const    bot  = &botAI[snum];
    auto const    pos  = &sprite[g_player[snum].ps->i].xyz;
    int32_t       best = -1;
    int64_t       bestScore = -1;
    // Exploring: distance matters much less than how long since we were there.
    int32_t const distWeight = DukeBot_Exploring(bot) ? 512 : 64;

    // Candidates: random spots, and while exploring every secret too (bots
    // know the maps like seasoned players do). Secrets only reachable by
    // flying are for bots with fuel to spare, and then worth more: few get
    // the chance.
    // A bot where there is no way back to the main area on foot (spawned in a
    // closed-off part, dropped into a pit) patrols the part it is in.
    // The cached search start only while fresh, by the same test the planner
    // uses (same sector, last second, within 48 units and 8 up or down).
    auto const bpth = &botPaths[snum];
    auto const bps  = g_player[snum].ps;
    int32_t    here = bpth->startNode;
    if ((unsigned)here >= (unsigned)g_nav.numNodes || bpth->startSect != bps->cursectnum || gameTick - bpth->startTick >= REALGAMETICSPERSEC
        || klabs(bps->pos.x - bpth->startPos.x) + klabs(bps->pos.y - bpth->startPos.y) >= 48 || klabs(bps->pos.z - bpth->startPos.z) >= (8 << 8))
        here = BotNav_NearestNode(pos, sprite[bps->i].sectnum, 512);
    // Not while jumping or flying (the nearest node may be in the pit below),
    // and not with fuel for the cheapest flight out of this trap.
    auto const    ps       = g_player[snum].ps;
    bool const    canFly   = ps->inv_amount[GET_JETPACK] >= NAV_JETPACK_RESERVE + 200;
    bool const    grounded = !ps->jetpack_on && (ps->on_ground || ((unsigned)ps->cursectnum < (unsigned)numsectors && sector[ps->cursectnum].lotag == ST_2_UNDERWATER));
    int32_t       trapRegion = grounded ? BotNav_TrapRegion(here) : -1;
    if (trapRegion >= 0)
    {
        int32_t const exitFuel = BotNav_TrapExitFuel(trapRegion);
        if (exitFuel != INT32_MAX && ps->inv_amount[GET_JETPACK] >= exitFuel + NAV_JETPACK_RESERVE)
            trapRegion = -1;  // We can fly out: patrol the main area.
    }

    auto consider = [&](int32_t node, bool secret, bool jet, int32_t minDist)
    {
        auto const    n = &g_nav.nodes[node];
        int32_t const d = ldist(pos, &n->pos);
        if (d < minDist)
            return;
        for (int32_t k = 0; k < ARRAY_SSIZE(bot->roamFailSect); k++)
            if (bot->roamFailSect[k] == n->sect && gameTick < bot->roamFailUntil[k])
                return;  // No way there a moment ago.
        int32_t const seen  = botVisit[snum][n->sect];
        int32_t const stale = seen ? min(gameTick - seen, 180 * REALGAMETICSPERSEC) : 240 * REALGAMETICSPERSEC;
        int64_t const score = ((int64_t)stale << (jet ? 13 : secret ? 12 : 10)) / (d / 64 + distWeight);  // Secrets count 4x, flying ones 8x.
        if (score > bestScore)
            bestScore = score, best = node;
    };

    int32_t const numSecret = (DukeBot_Exploring(bot) && trapRegion < 0) ? g_nav.numSecretNodes : 0;

    // Shut in behind a lock that opens only from its other side: patrol what
    // there is (the confined patrol below), looking again every few seconds,
    // and once a bot outside is on its way to the lock's switch wait just
    // inside the lock, to be there when it opens (E4L3's door 20 shuts again
    // after four seconds).
    bot->shutIn = 0;
    if (trapRegion < 0)
    {
        int16_t const lock = BotNav_ShutBy(here);
        int32_t const gate = BotNav_ShutGate(here);
        if (lock >= 0 && gate >= 0 && BotPath_SectorLockedShut(lock))
        {
            bot->shutIn = 1;
            if (BotPath_LockBeingOpened(lock))
                return gate;
        }
    }

    // Shut in for now, though not in a trap: the last plan searched the graph
    // and found no way to its goal, and everything we can reach fits in one
    // cost field (E2L6 sector 324, a spawn behind two locked doors whose
    // switches are outside). Patrol a spread of what we can reach, and the
    // secrets in it, for half a minute; random spots elsewhere fail to plan
    // one after another. Once someone opens a way out, the field no longer
    // fits and we patrol the map again.
    if (trapRegion < 0 && (botPaths[snum].noWay || gameTick < bot->confinedUntil) && BotPath_CostField(snum, BOTPATH_MAXEXPAND / 2) && BotPath_CostFieldComplete())
    {
        if (botPaths[snum].noWay)
            bot->confinedUntil = gameTick + 30 * REALGAMETICSPERSEC;
        int32_t reached = 0;
        for (int32_t i = 0; i < g_nav.numNodes; i++) reached += BotPath_CostToNode(i) >= 0;
        int32_t const stride = max(reached / 32, 1);
        int32_t       skip   = seed_krand(&bot->rand) % stride;
        for (int32_t i = 0; i < g_nav.numNodes; i++)
        {
            if (BotPath_CostToNode(i) < 0 || skip-- > 0)
                continue;
            skip = stride - 1;
            consider(i, false, false, 256);
        }
        for (int32_t k = 0; k < numSecret; k++)
        {
            int32_t const node = g_nav.secretNodes[k];
            bool const    jet  = g_nav.secretNeedsJet[k];
            if ((!jet || canFly) && BotPath_CostToNode(node) >= 0)
                consider(node, true, jet, 256);
        }
        if (bot_debug)
            OSD_Printf("CONFINED p%d sect %d reached %d noWay %d -> node %d sect %d\n", snum, g_player[snum].ps->cursectnum, reached, botPaths[snum].noWay, best,
                       best >= 0 ? g_nav.nodes[best].sect : -1);
        return best;
    }

    // Someone is shut in behind a lock that opens only from out here (E2L1: a
    // spawn drops players into a pool behind force fields whose switches are
    // in the base; E4L3: a ceiling door that shuts by itself, its touchplate
    // outside): one bot sets out for the lock's switch at once
    // (BotPath_OpenLock), then patrols as usual. It does not go in: the door
    // may shut behind it.
    if (trapRegion < 0 && BotNav_ShutBy(here) < 0)
        for (int32_t ALL_PLAYERS(other))
        {
            auto const po = g_player[other].ps;
            if (other == snum || po->dead_flag || sprite[po->i].extra <= 0)
                continue;
            // Not for someone who has not stirred since a bot last set out
            // for them (away from the keyboard, or happy where they are).
            if (botFetchTick[other] && klabs(sprite[po->i].x - botFetchPos[other].x) + klabs(sprite[po->i].y - botFetchPos[other].y) < 512)
                continue;
            int32_t const node = BotNav_NearestNode(&sprite[po->i].xyz, sprite[po->i].sectnum, 512);
            int16_t const lock = BotNav_ShutBy(node);
            if (lock >= 0 && BotPath_SectorLockedShut(lock) && BotPath_OpenLock(snum, lock))
            {
                botFetchTick[other] = max(gameTick, 1);
                botFetchPos[other]  = sprite[po->i].xy;
                if (bot_debug)
                    OSD_Printf("FETCH p%d: player %d is shut in at node %d sect %d behind lock %d\n", snum, other, node, g_nav.nodes[node].sect, lock);
                break;
            }
        }

    for (int32_t k = 0; k < 16 + numSecret; k++)
    {
        bool const    secret = (k >= 16);
        bool const    jet    = secret && g_nav.secretNeedsJet[k - 16];
        if (jet && !canFly)
            continue;
        int32_t const node = secret ? g_nav.secretNodes[k - 16] : (trapRegion >= 0) ? BotNav_RandomTrapNode(&bot->rand, trapRegion) : BotNav_RandomNode(&bot->rand);
        // Outside a trap, never aim into one (A* would refuse every plan).
        if (node < 0 || (trapRegion < 0 && BotNav_IsTrap(node)))
            continue;
        // Nor, without fuel, at a part only a flight gets into (E4L3: a fifth
        // of the map; the bot walked as near as it could and stood there).
        // (A bot that is in such a part itself goes anywhere it likes.)
        if (!canFly && trapRegion < 0 && BotNav_OnFoot(here) && !BotNav_OnFoot(node))
            continue;
        consider(node, secret, jet, (trapRegion >= 0) ? 256 : 1024);  // A trap region may be small.
    }
    return best;
}

// ---- Baseline combat ----------------------------------------------------------
// The original Dukebot combat code, unchanged, in the steps DukeBot_GetInput
// runs. Kept as the yardstick for A/B strength tests: with bot_ab 1 (offline
// tests only) odd-numbered bots fight with it, with bot_ab 2 all of them do.

static inline bool DukeBot_UseBaseline(int snum)
{
    return numplayers < 2 && (bot_ab == 2 || (bot_ab == 1 && (snum & 1)));
}

// Who we can see, and who to fight.
static void Baseline_Perceive(int snum, BotTick_t *t)
{
    auto const bot  = &botAI[snum];
    auto const p    = g_player[snum].ps;
    auto const pSpr = &sprite[p->i];

    // Who can we see? (A few times a second, staggered between bots.)
    if (((bot->cycleCount + snum) & 7) == 0)
        for (int32_t ALL_PLAYERS(other))
        {
            auto const po = g_player[other].ps;
            if (other != snum && !po->dead_flag && !(GTFLAGS(GAMETYPE_TDM) && p->team == po->team)
                && DukeBot_CanSee(&pSpr->xyz, pSpr->sectnum, &sprite[po->i].xyz, sprite[po->i].sectnum))
                DukeBot_SawPlayer(bot, other);
        }

    // If we can't see our target, or, given a small random chance, find someone else.
    if ((bot->cycleCount % 8) == 0)
    {
        vec3_t testPos = sprite[t->goalp->i].xyz;
        if (!DukeBot_CanSee(&pSpr->xyz, pSpr->sectnum, &testPos, sprite[t->goalp->i].sectnum) || !(seed_krand(&bot->rand) % 512))
        {
            bot->goalPlayer = snum;
            t->goalp        = g_player[snum].ps;
        }
    }

    if ((bot->goalPlayer == snum) || t->goalp->dead_flag)
    {
        int32_t lastDist = INT32_MAX;

        if (!bot->reactionTime)
            bot->reactionTime = BOT_MIN_REACTION_TIME + (seed_krand(&bot->rand) % ((BOT_MAX_REACTION_TIME + 1) - BOT_MIN_REACTION_TIME));

        for (int32_t ALL_PLAYERS(otherPlayer))
        {
            auto pOther = g_player[otherPlayer].ps;
            if (otherPlayer != snum && !(GTFLAGS(GAMETYPE_TDM) && p->team == pOther->team) && !pOther->dead_flag)
            {
                int32_t curDist = DukeBot_GetDistWithDummy(snum, &sprite[pOther->i].xyz);

                if (!DukeBot_CanSee(&pSpr->xyz, pSpr->sectnum, &sprite[pOther->i].xyz, sprite[pOther->i].sectnum))
                    curDist <<= 1;
                else
                    DukeBot_SawPlayer(bot, otherPlayer);

                if (pOther->dummyplayersprite != -1)
                {
                    auto    pOtherDummySpr = &sprite[pOther->dummyplayersprite];
                    int32_t dummyDist      = dist(&pSpr->xyz, &pOtherDummySpr->xyz);

                    if (!DukeBot_CanSee(&pSpr->xyz, pSpr->sectnum, &pOtherDummySpr->xyz, pOtherDummySpr->sectnum))
                        dummyDist <<= 1;

                    if (dummyDist < curDist)
                        curDist = dummyDist;
                }

                if (curDist < lastDist)
                {
                    lastDist        = curDist;
                    bot->goalPlayer = otherPlayer;
                    t->goalp        = g_player[otherPlayer].ps;
                }
            }
        }
    }
}

// Aim, fire, and where to stand while fighting.
static void Baseline_Fight(int snum, BotTick_t *t, input_t *syn)
{
    auto const bot   = &botAI[snum];
    auto const p     = g_player[snum].ps;
    auto const pSpr  = &sprite[p->i];
    auto const goalp = t->goalp;
    auto const gpSpr = t->gpSpr;

    if (!t->seePlayer && !bot->reactionTime)
        bot->reactionTime = BOT_MIN_REACTION_TIME + (seed_krand(&bot->rand) % ((BOT_MAX_REACTION_TIME + 1) - BOT_MIN_REACTION_TIME));

    if (!t->seePlayer)
        return;

    int32_t const gpDist     = t->gpDist;
    int32_t       fightDist  = max(fdmatrix[p->curr_weapon][goalp->curr_weapon], 128);
    int32_t       zAngle     = 100 - ((gpSpr->z - pSpr->z) * 8) / gpDist;
    int32_t       angleDelta = G_GetAngleDelta(pSpr->ang, getangle(gpSpr->x - pSpr->x, gpSpr->y - pSpr->y));

    hitdata_t hit;
    hitscan(&p->pos, p->cursectnum, sintable[(pSpr->ang + 512) & 2047], sintable[pSpr->ang & 2047], fix16_to_int(F16(100) - p->q16horiz - p->q16horizoff) * 32,
            &hit, CLIPMASK1);

    t->faceAngle = getangle(gpSpr->x - pSpr->x, gpSpr->y - pSpr->y);
    DukeBot_SawPlayer(bot, bot->goalPlayer);

    if (bot->reactionTime > 0)  // We haven't had time to react yet.
        bot->reactionTime--;
    else if (klabs(angleDelta) < 1024)  // Shoot when we're roughly facing our target.
        syn->bits |= BIT(SK_FIRE);

    // Handle special weapon cases.
    if (p->curr_weapon == RPG_WEAPON || p->curr_weapon == DEVISTATOR_WEAPON)
    {
        if (ldist(&pSpr->xyz, &hit.xyz) < (g_rpgBlastRadius + 512))
            syn->bits &= ~BIT(SK_FIRE);
    }

    if ((p->curr_weapon == HANDBOMB_WEAPON) && (!(seed_krand(&bot->rand) & 7)))
        syn->bits &= ~BIT(SK_FIRE);

    if ((gpSpr->yrepeat < 32) || (gpSpr->pal == 1))  // Target shrunk or frozen?
    {
        t->combatFlags |= BOT_COMBAT_STOMP;
        syn->bits &= ~BIT(SK_FIRE);
        fightDist = 0;
    }

    if (fightDist > 0)
        t->moveFlags |= BOT_MOVE_STRAFE;

    if (fightDist <= 128)
        t->combatFlags |= BOT_COMBAT_MELEE;

    // Back up for targets too far above us.
    if (!(t->combatFlags & (BOT_COMBAT_MELEE | BOT_COMBAT_STOMP)))
        fightDist = max(fightDist, (klabs(gpSpr->z - pSpr->z) >> 4));

    if (!t->prioritizeItems || (t->combatFlags & (BOT_COMBAT_MELEE | BOT_COMBAT_STOMP)))
    {
        vec2_t fightPos = { (gpSpr->x + ((pSpr->x - gpSpr->x) * fightDist / gpDist)), (gpSpr->y + ((pSpr->y - gpSpr->y) * fightDist / gpDist)) };

        syn->fvel += (fightPos.x - pSpr->x) * 2047 / gpDist;
        syn->svel += (fightPos.y - pSpr->y) * 2047 / gpDist;
    }

    if (gpDist > 980 && p->curr_weapon == KNEE_WEAPON)  // Don't kick if target is too far. Prevents boot slowdown.
        syn->bits &= ~BIT(SK_FIRE);
    else if (gpDist < 980 && p->curr_weapon != KNEE_WEAPON)  // We're close, give 'em the boot.
        syn->bits |= BIT(SK_QUICK_KICK);

    if (!bot->reactionTime)  // If we've had time to react, start turning.
    {
        syn->q16horz = min(max(fix16_from_int(zAngle) - p->q16horiz, F16(-MAXHORIZ)), F16(MAXHORIZ));
        syn->bits |= BIT(SK_AIMMODE);
    }
}

// Dodge projectiles and strafe; after navigation has set the movement.
static void Baseline_Evade(int snum, BotTick_t *t, input_t *syn)
{
    auto const bot   = &botAI[snum];
    auto const p     = g_player[snum].ps;
    auto const pSpr  = &sprite[p->i];
    auto const pSect = &sector[pSpr->sectnum];
    auto const goalp = t->goalp;
    auto const gpSpr = t->gpSpr;

    // Dodge incoming projectiles.
    for (int spr = headspritestat[STAT_PROJECTILE]; spr >= 0; spr = nextspritestat[spr])
    {
        int32_t dodgeSpeed = 0;
        switch (tileGetMapping(sprite[spr].picnum))
        {
            case TONGUE__: dodgeSpeed = 4; break;
            case FREEZEBLAST__: dodgeSpeed = 4; break;
            case SHRINKSPARK__: dodgeSpeed = 16; break;
            case RPG__: dodgeSpeed = 16; break;
            default: dodgeSpeed = 0; break;
        }

        if (dodgeSpeed)
        {
            vec3_t  projPos    = sprite[spr].xyz;
            int32_t angleDelta = G_GetAngleDelta(pSpr->ang, getangle(projPos.x - pSpr->x, projPos.y - pSpr->y));

            if (klabs(angleDelta) > 1024)  // Don't dodge projectiles we can't see.
                continue;

            for (int32_t dodgeCnt = 0; dodgeCnt <= 8; dodgeCnt++)
            {
                if (tmulscale11(projPos.x - pSpr->x, projPos.x - pSpr->x, projPos.y - pSpr->y, projPos.y - pSpr->y, (projPos.z - pSpr->z) >> 4,
                                (projPos.z - pSpr->z) >> 4)
                    < 3072)
                {
                    vec2_t d = { sintable[(sprite[spr].ang + 512) & 2047], sintable[sprite[spr].ang & 2047] };

                    int32_t dodgeDir;
                    if ((pSpr->x - projPos.x) * d.y > (pSpr->y - projPos.y) * d.x)
                        dodgeDir = -dodgeSpeed * 512;
                    else
                        dodgeDir = dodgeSpeed * 512;

                    syn->fvel -= mulscale17(d.y, dodgeDir);
                    syn->svel += mulscale17(d.x, dodgeDir);
                    t->dodging = true;
                }

                if (dodgeCnt < 7)
                {
                    projPos.x += (mulscale14(sprite[spr].xvel, sintable[(sprite[spr].ang + 512) & 2047]) << 2);
                    projPos.y += (mulscale14(sprite[spr].xvel, sintable[sprite[spr].ang & 2047]) << 2);
                    projPos.z += (sprite[spr].zvel << 2);
                }
            }
        }
    }

    // Combat strafing.
    if (t->moveFlags & BOT_MOVE_STRAFE)
    {
        int32_t strafeClock = (int32_t)(bot->cycleCount * TICSPERFRAME) + snum * 13468;
        int32_t strafeVal   = sintable[(strafeClock << 6) & 2047];

        strafeVal += sintable[((strafeClock + 4245) << 5) & 2047];
        strafeVal += sintable[((strafeClock + 6745) << 4) & 2047];
        strafeVal += sintable[((strafeClock + 15685) << 3) & 2047];

        if (t->seePlayer && !t->prioritizeItems && !(t->combatFlags & BOT_COMBAT_MELEE))
        {
            int32_t dx = sintable[(sprite[goalp->i].ang + 512) & 2047];
            int32_t dy = sintable[sprite[goalp->i].ang & 2047];

            if ((pSpr->x - gpSpr->x) * dy > (pSpr->y - gpSpr->y) * dx)
                strafeVal += 8192;
            else
                strafeVal -= 8192;

            if ((t->gpDist > 256) && !(seed_krand(&bot->rand) % 200) && pSect->lotag != ST_2_UNDERWATER)  // Randomly jump around a bit in battle.
            {
                // ...but only where a hop in any direction lands on safe ground.
                bool safe = true;
                for (int32_t a = 0; a < 2048 && safe; a += 512)
                {
                    int32_t fv = sintable[(a + 512) & 2047] >> 3, sv = sintable[a & 2047] >> 3;
                    safe = !BotPath_LedgeGuard(snum, &fv, &sv);
                }
                if (safe)
                    syn->bits |= BIT(SK_JUMP);
            }
        }

        // A wall close on the side we strafe to, and clearly more room on the
        // other side: strafe the other way.
        {
            int32_t const here  = BotPath_FeelerDist(snum, (strafeVal >= 0 ? t->faceAngle + 512 : t->faceAngle + 1536) & 2047, 512);
            int32_t const there = (here < 256) ? BotPath_FeelerDist(snum, (strafeVal >= 0 ? t->faceAngle + 1536 : t->faceAngle + 512) & 2047, 512) : 0;
            if (here < 256 && there >= here + 128)
                strafeVal = -strafeVal;
        }

        syn->fvel += ((sintable[(t->faceAngle + 1024) & 2047] * strafeVal) >> 17);
        syn->svel += ((sintable[(t->faceAngle + 512) & 2047] * strafeVal) >> 17);
    }
}

// Weapon switching and inventory.
static void Baseline_Inventory(int snum, BotTick_t *t, input_t *syn)
{
    auto const bot = &botAI[snum];
    auto const p   = g_player[snum].ps;

    if (((p->curr_weapon <= PISTOL_WEAPON) || (p->curr_weapon == TRIPBOMB_WEAPON)) && !(bot->cycleCount % 30) && !t->blastWeaponSwitch)
    {
        for (int32_t i = MAX_WEAPONS - 1; i > 0; i--)
        {
            if (i == TRIPBOMB_WEAPON)
                continue;

            if (p->gotweapon[i] && p->ammo_amount[i])
            {
                syn->bits |= (i + 1) << SK_WEAPON_BITS;
                break;
            }
        }
    }

    if ((p->inv_amount[GET_FIRSTAID] > 0) && (p->last_extra < 100) && ((seed_krand(&bot->rand) % 25) == 0))
        syn->bits |= BIT(SK_MEDKIT);

    if (t->seePlayer && (p->inv_amount[GET_STEROIDS] >= 400) && (!(seed_krand(&bot->rand) % 100) || p->curr_weapon == KNEE_WEAPON))
        syn->bits |= BIT(SK_STEROIDS);
}

void DukeBot_GetInput(int snum, input_t *syn)
{
    BotNav_UpdateFloats();  // Nodes on floors a switch moved: once per tick, before any bot thinks.
    BotNav_UpdateFrames();  // Moving sectors: likewise (after the floats: it pairs links by node height).
    BotCombat_Tick();       // How every player moved: once per tick, likewise.

    auto const bot  = &botAI[snum];
    auto const p    = g_player[snum].ps;
    auto const pSpr = &sprite[p->i];

    syn->fvel    = 0;
    syn->svel    = 0;
    syn->q16avel = 0;
    syn->q16horz = 0;
    bool pitchAimed = false;  // The path code aimed the pitch this tick (a blast).
    syn->bits    = 0;
    syn->extbits = 0;

    if (!bot->active || ud.limit_hit || ud.pause_on)
        return;

    // A freezer kill leaves a statue: no health, palette 1 and dead_flag
    // unset (P_HandleDeath). It thaws with 1 health (GAME.CON's THAWTIME)
    // unless someone shatters it; then the sprite is invisible and Use
    // respawns, as after any death. Frozen, there is nothing to do: a plan
    // only trips the stuck check and marks good links as failed.
    bool const frozen = !p->dead_flag && pSpr->extra <= 0 && pSpr->pal == 1;
    if (frozen && !(pSpr->cstat & CSTAT_SPRITE_INVISIBLE))
    {
        botPaths[snum].valid = 0;
        return;
    }

    if (p->dead_flag || frozen)
    {
        if (bot->respawnTime++ == 0)
            DukeBot_NewRoute(snum);
        botPaths[snum].valid = 0;
        // The next life starts somewhere else with the pistol alone: choose
        // the item goal and the patrol spot afresh.
        bot->goalSprite          = -1;
        bot->goalSpriteScore     = 0;
        bot->lastGoalSprite      = -1;
        bot->seekSpriteFailCount = 0;
        bot->seekSpriteCooldown  = 0;
        bot->roamNode            = -1;
        bot->patrolUntil         = 0;

        if ((bot->respawnTime >= BOT_MAX_RESPAWN_TIME) || (bot->respawnTime >= BOT_MIN_RESPAWN_TIME && !(seed_krand(&bot->rand) % 64)))
            syn->bits |= BIT(SK_OPEN);

        return;
    }

    bot->respawnTime = 0;

    if (pSpr->sectnum == -1)  // If we're in void, there's nothing else we can do. Bail.
        return;

    botVisit[snum][pSpr->sectnum] = max(gameTick, 1);

    bool const baseline = DukeBot_UseBaseline(snum);
    BotTick_t  t        = {};
    t.goalp             = g_player[bot->goalPlayer].ps;
    t.navWeapon         = -1;

    // ---- Who to fight ------------------------------------------------------
    if (baseline)
        Baseline_Perceive(snum, &t);
    else
        BotCombat_Perceive(snum, &t);

    // ---- Item goal ----------------------------------------------------------
    if (bot->seekSpriteCooldown > 0)
        bot->seekSpriteCooldown--;

    // Shrunk, a player takes nothing (every pickup in GAME.CON starts with "ifp pshrunk").
    bool const shrunk = pSpr->yrepeat < 32;
    if (shrunk && bot->goalSprite != -1)
    {
        bot->goalSprite          = -1;
        bot->goalSpriteScore     = 0;
        bot->seekSpriteFailCount = 0;
    }

    if (bot->goalSprite != -1)
    {
        // Just taken (respawn timer only started): somebody - maybe us - got it.
        int32_t const respawn   = DukeBot_ItemRespawnTicks(bot->goalSprite);
        bool const    justTaken = respawn >= 0 && respawn > g_itemRespawnTime - REALGAMETICSPERSEC;

        if (bot->seekSpriteFailCount > BOT_SEEK_GIVEUP || justTaken || !DukeBot_IsGoalItemValid(bot->goalSprite)
            || DukeBot_GetSpriteScore(snum, bot->goalSprite) <= 0)
        {
            // Gone (picked up by someone, or respawning) rather than given up on.
            if ((justTaken || !DukeBot_IsGoalItemValid(bot->goalSprite)) && bot->seekSpriteFailCount < BOT_SEEK_GIVEUP)
                bot->itemsPicked++;

            bot->lastGoalSprite      = bot->goalSprite;
            bot->goalSprite          = -1;
            bot->goalSpriteScore     = 0;
            bot->seekSpriteFailCount = 0;
            bot->seekSpriteCooldown  = 15;
        }
    }

    // Collect / explore phases.
    if (gameTick >= bot->phaseUntil)
    {
        bool const explore = (bot->exploreUntil == 0);  // 0 while collecting.
        bot->exploreUntil  = explore ? gameTick + BOT_EXPLORE_TIME : 0;
        bot->phaseUntil    = gameTick + (explore ? BOT_EXPLORE_TIME : BOT_COLLECT_TIME);
        bot->patrolUntil   = gameTick;  // Pick a new spot for the new phase.
        if (explore && bot->goalSprite != -1 && pSpr->extra >= 40 && bot->goalSpriteScore < 50)
        {
            bot->goalSprite      = -1;  // Leave it for later.
            bot->goalSpriteScore = 0;
        }
    }

    if (!shrunk && !bot->seekSpriteCooldown && (bot->goalSprite == -1 || bot->seekSpriteFailCount > BOT_SEEK_LOOKFORBETTER))
        DukeBot_ChooseItem(snum);

    // ---- Situation ----------------------------------------------------------
    auto const goalp    = t.goalp;
    auto const gpSpr    = &sprite[goalp->i];
    auto const gItemSpr = (bot->goalSprite != -1) ? &sprite[bot->goalSprite] : NULL;

    t.gpSpr           = gpSpr;
    if (baseline)  // (The current code decides in BotCombat_Perceive: it notices less than it could see.)
        t.seePlayer = ((bot->goalPlayer != snum) && !goalp->dead_flag && DukeBot_CanSee(&pSpr->xyz, pSpr->sectnum, &gpSpr->xyz, gpSpr->sectnum));
    t.prioritizeItems = ((pSpr->extra <= 50) || (p->curr_weapon == KNEE_WEAPON && p->inv_amount[GET_STEROIDS] == 0)
                         || (p->ammo_amount[p->curr_weapon] <= (p->max_ammo_amount[p->curr_weapon] >> 3)));
    // With the pistol alone and a gun as the goal: keep going for the gun,
    // firing on the way, rather than stand and fight with the pistol. (Not
    // for the original code, which the A/B test keeps as it was.)
    if (!baseline && gItemSpr && !DukeBot_Armed(p) && DukeBot_ItemGun(p, bot->goalSprite) >= 0 && DukeBot_ItemRespawnTicks(bot->goalSprite) <= 0)
        t.prioritizeItems = true;
    t.gpDist          = max(ldist(&pSpr->xyz, &gpSpr->xyz), 1);
    t.faceAngle       = fix16_to_int(p->q16ang);

    bool const seePlayer = t.seePlayer;

    // ---- Combat -------------------------------------------------------------
    if (baseline)
        Baseline_Fight(snum, &t, syn);
    else
        BotCombat_Fight(snum, &t, syn);

    // ---- Navigation ---------------------------------------------------------
    // While fighting at range the combat code positions us directly. Otherwise
    // walk the nav graph to: the chosen item, else the enemy, else a roam node.
    if (baseline)  // (The current code decides in BotCombat_Fight.)
        t.combatMove = seePlayer && (!t.prioritizeItems || (t.combatFlags & (BOT_COMBAT_MELEE | BOT_COMBAT_STOMP)));
    bool const fightingNearItem = t.combatMove && gItemSpr && ldist(&pSpr->xyz, &gItemSpr->xyz) < 1024;

    int32_t navFvel = 0, navSvel = 0;  // What navigation alone asked for.
    if (g_nav.built && (!t.combatMove || fightingNearItem))
    {
        vec3_t  goal;
        int16_t goalSect;
        bool    roaming = false, hunting = false;

        if (bot_testGoalSect >= 0 && numplayers < 2 && bot_testGoalSect < numsectors && g_nav.sectNumNodes[bot_testGoalSect] > 0)
        {
            // Offline test (bot_goto): straight for the given sector.
            auto const n = &g_nav.nodes[g_nav.sectFirstNode[bot_testGoalSect]];
            goal         = n->pos;
            goalSect     = n->sect;
        }
        else if (gItemSpr)
        {
            goal     = gItemSpr->xyz;
            goalSect = gItemSpr->sectnum;
        }
        else if (bot->goalPlayer != snum && !goalp->dead_flag && gameTick >= bot->roamUntil
                 && (seePlayer || gameTick - bot->lastSeenTick[bot->goalPlayer] < BOT_HUNT_MEMORY) && bot->lastSeenSect[bot->goalPlayer] >= 0)
        {
            // Hunt: where we saw them (we don't know where they went since).
            hunting  = true;
            goal     = seePlayer ? gpSpr->xyz : bot->lastSeenPlayerPos[bot->goalPlayer];
            goalSect = seePlayer ? gpSpr->sectnum : bot->lastSeenSect[bot->goalPlayer];
        }
        else
        {
            // Patrol: go somewhere we have not been for a while.
            roaming = true;
            if (gameTick >= bot->patrolUntil)
            {
                bot->roamNode    = DukeBot_ChoosePatrol(snum);
                bot->patrolUntil = gameTick + (bot->shutIn ? 5 * REALGAMETICSPERSEC : BOT_PATROL_TIME);
            }
            if (bot->roamNode >= 0)
            {
                goal     = g_nav.nodes[bot->roamNode].pos;
                goalSect = g_nav.nodes[bot->roamNode].sect;
            }
            else
            {
                goal     = pSpr->xyz;
                goalSect = pSpr->sectnum;
            }
        }

        botPaths[snum].dbgCtx = (fightingNearItem ? BOTPATH_CTX_COMBAT : 0) | (seePlayer ? BOTPATH_CTX_SEE : 0) | (gItemSpr ? BOTPATH_CTX_ITEM : 0)
                                | (roaming ? BOTPATH_CTX_ROAM : 0) | ((t.moveFlags & BOT_MOVE_STRAFE) ? BOTPATH_CTX_STRAFE : 0);

        BotPath_SetGoalId(snum, gItemSpr ? bot->goalSprite : roaming ? BOTPATH_GOAL_ROAM + max(bot->roamNode, 0) : BOTPATH_GOAL_PLAYER + bot->goalPlayer);

        BotDebug_NoteGoal(snum, gItemSpr ? bot->goalSprite : roaming ? BOTPATH_GOAL_ROAM + max(bot->roamNode, 0) : BOTPATH_GOAL_PLAYER + bot->goalPlayer,
                          botPaths[snum].dbgCtx);

        BotMove_t mv;
        BotPath_MoveTo(snum, &goal, goalSect, &mv);

        syn->fvel += mv.fvel;
        syn->svel += mv.svel;
        navFvel = mv.fvel, navSvel = mv.svel;
        syn->bits |= mv.bits;
        t.navWeapon = mv.wantWeapon;

        if ((!seePlayer || mv.faceUse) && mv.faceAngle >= 0)
            t.faceAngle = mv.faceAngle;
        // Standing on a taken item's spot until it is back: watch the room
        // (the longest clear direction of eight), not the wall or the drop the
        // walk there happened to end facing (E2L3 407).
        if (gItemSpr && mv.arrived && !seePlayer && !mv.faceUse && DukeBot_ItemRespawnTicks(bot->goalSprite) >= 0)
        {
            int32_t bestDist = 0, bestAng = -1;
            for (int32_t k = 0; k < 8; k++)
            {
                int32_t const d = BotPath_FeelerDist(snum, k * 256, 8192);
                if (d > bestDist)
                    bestDist = d, bestAng = k * 256;
            }
            if (bestAng >= 0)
                t.faceAngle = bestAng;
        }
        if (seePlayer && mv.faceUse)
            syn->bits &= ~BIT(SK_FIRE);  // Turned away to open a door: don't waste the shot.

        // Blowing open a breakable wall: right weapon, aim (pitch as in
        // combat), fire once lined up. A visible enemy comes first.
        if (!seePlayer)
        {
            if (mv.wantWeapon >= 0 && p->curr_weapon != mv.wantWeapon)
            {
                // Press the weapon key now and then, not held (a held key
                // keeps restarting the switch).
                if ((bot->cycleCount & 7) == 0)
                    syn->bits |= (mv.wantWeapon + 1) << SK_WEAPON_BITS;
                t.blastWeaponSwitch = true;
            }
            if (mv.fire && mv.aimSprite < 0 && mv.aimWall >= 0)
            {
                // A pane of glass: the point the path code picked on it.
                vec3_t const  mid    = { mv.aimX, mv.aimY, mv.aimZ };
                int32_t const range  = max(ldist(&pSpr->xyz, &mid), 1);
                int32_t const zAngle = 100 - ((mv.aimZ - p->pos.z) * 8) / range;
                int32_t const dHoriz = zAngle - fix16_to_int(p->q16horiz);
                syn->q16horz         = min(max(fix16_from_int(zAngle) - p->q16horiz, F16(-MAXHORIZ)), F16(MAXHORIZ));
                pitchAimed           = true;
                syn->bits |= BIT(SK_AIMMODE);
                if (klabs(G_GetAngleDelta(pSpr->ang, mv.faceAngle)) < 24 && klabs(dHoriz) < 6 && (mv.wantWeapon < 0 || p->curr_weapon == mv.wantWeapon))
                    syn->bits |= BIT(SK_FIRE);
            }
            if (mv.fire && mv.aimSprite >= 0)
            {
                auto const    trg    = &sprite[mv.aimSprite];
                int32_t const range  = max(ldist(&pSpr->xyz, &trg->xyz), 1);
                int32_t const zAngle = 100 - ((mv.aimZ - p->pos.z) * 8) / range;
                int32_t const dHoriz = zAngle - fix16_to_int(p->q16horiz);
                syn->q16horz         = min(max(fix16_from_int(zAngle) - p->q16horiz, F16(-MAXHORIZ)), F16(MAXHORIZ));
                pitchAimed           = true;
                syn->bits |= BIT(SK_AIMMODE);
                int32_t const dAng = G_GetAngleDelta(pSpr->ang, mv.faceAngle);
                if (klabs(dAng) < 24 && klabs(dHoriz) < 6 && (mv.wantWeapon < 0 || p->curr_weapon == mv.wantWeapon))
                    syn->bits |= BIT(SK_FIRE);
                if (bot_debug && (bot->cycleCount & 15) == 0)
                    OSD_Printf("AIM p%d spr %d pic %d stat %d shade %d range %d dAng %d dHoriz %d horiz %d weapon %d/%d ammo %d fire %d trgz %d eyez %d\n", snum,
                               mv.aimSprite, (int)trg->picnum, (int)trg->statnum, (int)trg->shade, range, dAng, dHoriz, fix16_to_int(p->q16horiz), p->curr_weapon,
                               mv.wantWeapon, p->ammo_amount[p->curr_weapon], !!(syn->bits & BIT(SK_FIRE)), mv.aimZ, p->pos.z);
            }
            // Out of the blast of our pipebombs: set them off.
            if (mv.detonate && p->curr_weapon == HANDREMOTE_WEAPON && p->kickback_pic == 0)
                syn->bits |= BIT(SK_FIRE);
        }

        if (gItemSpr)
        {
            if (mv.failed)
                bot->seekSpriteFailCount = BOT_SEEK_GIVEUP + 1;  // Abandon now; pick something else.
            else if (mv.arrived && DukeBot_ItemRespawnTicks(bot->goalSprite) >= 0)
            {
                // Waiting for it to respawn, unless that is still a long way off.
                if (DukeBot_ItemRespawnTicks(bot->goalSprite) > DukeBot_RespawnSlack(bot->goalSpriteScore) + 2 * REALGAMETICSPERSEC)
                    bot->seekSpriteFailCount = BOT_SEEK_GIVEUP + 1;
            }
            else if (mv.arrived && (gItemSpr->statnum != STAT_ACTOR || actor[bot->goalSprite].t_data[0] >= 8)
                     && klabs(p->pos.x - gItemSpr->x) + klabs(p->pos.y - gItemSpr->y) < 640)
            {
                // On top of it but it's still there: let it go, and leave it
                // alone for three minutes. (Not in the first ticks after it
                // came back: GAME.CON hands nothing out before "ifcount 6",
                // and a bot that had waited on the spot gave up a tick early.
                // A thing no player has seen yet is asleep and counts nothing.
                // Not far from it either: the path code also reports the end
                // of a detour, and a thing on a train has moved on.)
                // At once when it is out of the game's reach from here: out
                // of sight in a niche (the game looks from 0 to 41 units over
                // the thing), or with the height alone over 844 in
                // A_FindPlayer's measure (USER.CON's RETRIEVEDISTANCE): under
                // a walkway. A swimmer can still sink to it.
                bool const sees = cansee(gItemSpr->x, gItemSpr->y, gItemSpr->z - (8 << 8), gItemSpr->sectnum, p->pos.x, p->pos.y, p->pos.z, pSpr->sectnum)
                                  || cansee(gItemSpr->x, gItemSpr->y, gItemSpr->z - (40 << 8), gItemSpr->sectnum, p->pos.x, p->pos.y, p->pos.z, pSpr->sectnum);
                bool const zOut = (klabs(p->pos.z - gItemSpr->z + (28 << 8)) >> 4) >= 844 && sector[p->cursectnum].lotag != ST_2_UNDERWATER;
                bot->seekSpriteFailCount += (!sees || zOut) ? BOT_SEEK_GIVEUP + 1 : 30;
                if (bot->seekSpriteFailCount > BOT_SEEK_GIVEUP)
                {
                    bot->noTakeSprite[bot->noTakeNext] = bot->goalSprite;
                    bot->noTakePic[bot->noTakeNext]    = gItemSpr->picnum;
                    bot->noTakeUntil[bot->noTakeNext]  = gameTick + 180 * REALGAMETICSPERSEC;
                    bot->noTakeNext                    = (bot->noTakeNext + 1) % ARRAY_SSIZE(bot->noTakeSprite);
                    if (bot_debug)
                    {
                        int       nd = 0;
                        int const np = A_FindPlayer(gItemSpr, &nd);
                        OSD_Printf("NOTAKE p%d item %d pic %d at %d %d %d sect %d, bot at %d %d %d sect %d, sees %d, score %d, owner %d count %d, nearest p%d %d\n",
                                   snum, bot->goalSprite, (int)gItemSpr->picnum, (int)gItemSpr->x, (int)gItemSpr->y, (int)gItemSpr->z, (int)gItemSpr->sectnum,
                                   p->pos.x, p->pos.y, p->pos.z, p->cursectnum, (int)sees, DukeBot_GetSpriteScore(snum, bot->goalSprite), (int)gItemSpr->owner,
                                   (int)actor[bot->goalSprite].t_data[0], np, nd);
                    }
                }
            }
            else if (botPaths[snum].stuckEvents && (bot->cycleCount & 15) == 0)
                bot->seekSpriteFailCount++;
        }

        if (roaming && mv.arrived)
            bot->roamNode = -1, bot->patrolUntil = gameTick;  // Next spot right away.
        else if (roaming && mv.failed)
        {
            // Unreachable: try another in a moment, and none in that sector
            // for two minutes when the search found no way there (not when
            // the trouble is where we stand).
            // (Not while shrunk: then there is no way up anything.)
            if (bot->roamNode >= 0 && botPaths[snum].noWay && !shrunk)
            {
                bot->roamFailSect[bot->roamFailNext]  = g_nav.nodes[bot->roamNode].sect;
                bot->roamFailUntil[bot->roamFailNext] = gameTick + 120 * REALGAMETICSPERSEC;
                bot->roamFailNext                     = (bot->roamFailNext + 1) % ARRAY_SSIZE(bot->roamFailSect);
            }
            bot->roamNode = -1, bot->patrolUntil = gameTick + REALGAMETICSPERSEC;
        }
        else if (hunting && mv.arrived && !seePlayer)
            bot->lastSeenTick[bot->goalPlayer] = INT32_MIN / 2;  // They're gone from where we saw them.
        else if (hunting && mv.failed)
            bot->roamUntil = gameTick + 3 * REALGAMETICSPERSEC;  // Can't reach the enemy: patrol for a bit.
    }

    // ---- Dodging and strafing -----------------------------------------------
    if (baseline)
        Baseline_Evade(snum, &t, syn);
    else
        BotCombat_Evade(snum, &t, syn);

    // Jetpack only for planned flights: switch it off otherwise (edge-triggered key).
    if (p->jetpack_on && !BotPath_UsingJetpack(snum) && !(syn->bits & BIT(SK_JETPACK)) && !(bot->cycleCount & 1))
        syn->bits |= BIT(SK_JETPACK);

    // ---- Weapons and inventory ----------------------------------------------
    if (baseline)
        Baseline_Inventory(snum, &t, syn);
    else
        BotCombat_Inventory(snum, &t, syn);

    // Don't strafe or dodge off a deadly ledge or into lava. Planned nav
    // movement is safe by construction and is left alone.
    // Planned movement only gets the momentum check (brake before a corner
    // if the slide would carry us over a deadly edge).
    {
        bool const unplanned = t.combatMove || t.dodging || (t.moveFlags & BOT_MOVE_STRAFE) || !p->on_ground;
        int32_t    fvel = syn->fvel, svel = syn->svel;
        bool       guarded = BotPath_LedgeGuard(snum, &fvel, &svel, !unplanned);
        if (guarded && !baseline && (t.moveFlags & BOT_MOVE_STRAFE) && !t.combatMove && !t.dodging && p->on_ground)
        {
            // Strafing on top of the path would take us over: just follow the path.
            fvel = navFvel, svel = navSvel;
            BotPath_LedgeGuard(snum, &fvel, &svel, true);
        }
        if (guarded)
            syn->fvel = fvel, syn->svel = svel;

        // Debug context for the next STUCK line (observation only).
        auto const bp  = &botPaths[snum];
        bp->dbgPrevCtx = (t.dodging ? BOTPATH_CTX_DODGE : 0) | (guarded ? BOTPATH_CTX_LEDGE : 0) | ((t.moveFlags & BOT_MOVE_STRAFE) ? BOTPATH_CTX_STRAFE : 0)
                         | (t.combatMove ? BOTPATH_CTX_COMBAT : 0);
        bp->dbgPrevFvel = syn->fvel, bp->dbgPrevSvel = syn->svel;
    }

    // Cap velocity at what a running human can do.
    syn->fvel = clamp(syn->fvel, -BOT_MAXSPEED, BOT_MAXSPEED);
    syn->svel = clamp(syn->svel, -BOT_MAXSPEED, BOT_MAXSPEED);

    // Hold run key if we're moving fast enough. Looks nicer.
    if ((klabs(syn->fvel) > BOT_MAXSPEED >> 2) || (klabs(syn->svel) > BOT_MAXSPEED >> 2))
        syn->bits |= BIT(SK_RUN);

    // Turning: proportional, eased in, with a cap. Combat can snap like a
    // player flicking the mouse; walking around turns more smoothly.
    {
        int32_t const delta   = (((t.faceAngle + 1024 - pSpr->ang) & 2047) - 1024);
        int32_t const maxTurn = t.aimSnap ? 160 : seePlayer ? 127 : 64;
        int32_t       turn    = t.aimSnap ? delta : seePlayer ? (delta >> 1) : (delta * 3) / 8;
        if (turn == 0 && delta != 0)
            turn = ksgn(delta);
        syn->q16avel = fix16_from_int(clamp(turn, -maxTurn, maxTurn));
    }

    // A rocket about to leave goes where it was aimed when fire was pressed.
    int32_t heldAng, heldHoriz;
    if (!baseline && BotCombat_HeldShot(snum, &heldAng, &heldHoriz))
    {
        syn->q16avel = fix16_from_int(clamp(G_GetAngleDelta(pSpr->ang, heldAng), -160, 160));
        syn->q16horz = clamp(fix16_from_int(heldHoriz) - p->q16horiz, F16(-MAXHORIZ), F16(MAXHORIZ));
        pitchAimed   = true;
    }

    // Nobody to aim at: bring the view back to level over a few ticks. Aiming
    // is the only thing that sets the pitch, so a bot kept the last fight's
    // pitch and ran around looking at the floor or the ceiling.
    if (!baseline && !seePlayer && !pitchAimed && syn->q16horz == 0)
        syn->q16horz = fix16_from_int(clamp(100 - fix16_to_int(p->q16horiz), -8, 8));

    // Test report counters (never read by decisions).
    if (seePlayer)
    {
        bot->statSeeTicks++;
        if (syn->bits & BIT(SK_FIRE))
            bot->statFireTicks++;
    }

    bot->cycleCount++;
}
