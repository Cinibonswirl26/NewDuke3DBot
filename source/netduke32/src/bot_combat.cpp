//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Bot combat. See bot_combat.h. Units: Build angles (2048 to a circle),
// world units, game ticks (30 a second). Integer math only.

#include "duke3d.h"
#include "dukebot.h"
#include "bot_combat.h"
#include "bot_path.h"
#include "bot_nav.h"
#include "bot_debug.h"

// ---- Per-bot state --------------------------------------------------------

typedef struct
{
    int32_t target;          // Player we are aiming at (-1: none).
    int32_t acquireTick;     // When we last (re)acquired the target.
    int32_t reactUntil;      // No firing before this tick (reaction time).
    int32_t shotTick, shotAng, shotHoriz;  // A rocket's fire press: when, and where we pointed (BotCombat_HeldShot).
    int32_t aimErrAng;       // Aim error, Build angle units, settles while we track.
    int32_t aimErrHoriz;     // Aim error, horiz units.
    int32_t strafeDir;       // -1 / +1.
    int32_t strafeUntil;     // When to think about switching strafe direction.
    int32_t lastHealth;      // To notice being hit.
    int32_t hurtBy, hurtTick;  // Who last hurt us, and when.
    int32_t weaponTick;      // Last weapon choice (choices are made a few times a second).
    int32_t wantWeapon;      // Weapon we are switching to (-1: none).
    int32_t noticed[MAXPLAYERS];  // Last tick each player was noticed (seen in view, heard, or hit us).
    int32_t sighted[MAXPLAYERS];  // Last tick each player was in sight and noticed (not heard).
} BotCombat_t;

static BotCombat_t botCombat[MAXPLAYERS];

// Every player's movement over the last tick, for leading projectiles.
static vec3_t  trackPos[MAXPLAYERS];
static vec3_t  trackVel[MAXPLAYERS];
static int32_t trackTick = INT32_MIN;

// Projectile speeds in world units per tick (A_MoveSprite moves a projectile
// xvel/2 per tick: xvel * TICSPERFRAME << 11 >> 14).
#define COMBAT_RPG_SPEED     322  // RPG, devastator, freezer: xvel 644.
#define COMBAT_SHRINK_SPEED  384  // Shrinker: xvel 768.
#define COMBAT_HUNT_SECONDS  5

#define COMBAT_VIEW_HALF     384   // Half of the view cone we notice enemies in (about 67 degrees).
#define COMBAT_FEEL_DIST     768   // Closer than this we notice enemies anywhere (footsteps).
#define COMBAT_HEAR_DIST     6144  // We hear gunfire this far (also through walls).
#define COMBAT_MEMORY        (3 * REALGAMETICSPERSEC)  // A noticed enemy stays noticed while in sight; out of sight this long.

void BotCombat_Reset(int snum)
{
    auto const c = &botCombat[snum];
    Bmemset(c, 0, sizeof(*c));
    c->target     = -1;
    c->hurtBy     = -1;
    c->wantWeapon = -1;
    c->strafeDir  = (snum & 1) ? 1 : -1;
    c->lastHealth = g_player[snum].ps ? sprite[g_player[snum].ps->i].extra : 0;
    for (int32_t i = 0; i < MAXPLAYERS; i++) c->noticed[i] = c->sighted[i] = INT32_MIN / 2;
}

// A rocket leaves a few ticks after the fire press (FireDelay), wherever the
// player points by then: the line of fire was checked at the press, so the bot
// holds that aim until the rocket is out. (Half of all self-kills were rockets
// that went off within two ticks of leaving, the impact expected thousands of
// units away: the bot had turned to a wall or a corner beside it.)
bool BotCombat_HeldShot(int snum, int32_t *ang, int32_t *horiz)
{
    auto const c = &botCombat[snum];
    auto const p = g_player[snum].ps;
    int const  w = p->curr_weapon;
    if (w != RPG_WEAPON && w != DEVISTATOR_WEAPON)
        return false;
    int32_t const delay = PWEAPON(snum, w, FireDelay);
    if (c->shotTick <= 0 || gameTick - c->shotTick > delay + 1 || p->kickback_pic > delay)
        return false;
    *ang = c->shotAng, *horiz = c->shotHoriz;
    return true;
}

void BotCombat_ResetAll(void)
{
    for (int32_t i = 0; i < MAXPLAYERS; i++)
    {
        BotCombat_Reset(i);
        trackVel[i] = {};
        if (g_player[i].ps)
            trackPos[i] = sprite[g_player[i].ps->i].xyz;
    }
    trackTick = INT32_MIN;
}

// Once per tick, before any bot thinks: how every player moved since the last tick.
void BotCombat_Tick(void)
{
    if (trackTick == gameTick)
        return;
    bool const fresh = (trackTick == gameTick - 1);
    trackTick        = gameTick;
    for (int32_t ALL_PLAYERS(i))
    {
        auto const ps = g_player[i].ps;
        if (ps == NULL)
            continue;
        vec3_t const pos = sprite[ps->i].xyz;
        vec3_t       v   = { pos.x - trackPos[i].x, pos.y - trackPos[i].y, pos.z - trackPos[i].z };
        // Teleports, respawns and first ticks are not movement.
        if (!fresh || ps->dead_flag || klabs(v.x) + klabs(v.y) > 512 || klabs(v.z) > (64 << 8))
            v = {};
        trackVel[i] = v;
        trackPos[i] = pos;
    }
}

// ---- Helpers --------------------------------------------------------------

static inline bool Combat_IsEnemy(int snum, int other)
{
    if (other == snum || (unsigned)other >= MAXPLAYERS)
        return false;
    auto const p  = g_player[snum].ps;
    auto const po = g_player[other].ps;
    return po != NULL && !po->dead_flag && sprite[po->i].extra > 0 && !(GTFLAGS(GAMETYPE_TDM) && p->team == po->team);
}

// Vertical middle of a sprite (what autoaim aims at).
static inline int32_t Combat_SpriteMidZ(spritetype const *spr)
{
    return spr->z - ((spr->yrepeat * tilesiz[spr->picnum].y) << 1);
}

// Can we see the other player: from our eye to their head, chest or knees.
static bool Combat_CanSee(int snum, int other)
{
    auto const p   = g_player[snum].ps;
    auto const spr = &sprite[g_player[other].ps->i];
    if ((unsigned)p->cursectnum >= (unsigned)numsectors || (unsigned)spr->sectnum >= (unsigned)numsectors)
        return false;
    int32_t const top = spr->z - ((spr->yrepeat * tilesiz[spr->picnum].y) << 2);
    int32_t const zs[3] = { top + (4 << 8), Combat_SpriteMidZ(spr), spr->z - (8 << 8) };
    for (int32_t k = 0; k < 3; k++)
        if (cansee(p->pos.x, p->pos.y, p->pos.z, p->cursectnum, spr->x, spr->y, zs[k], spr->sectnum, CSTAT_WALL_1WAY | CSTAT_WALL_BLOCK_HITSCAN))
            return true;
    return false;
}

// Is a player firing a loud weapon right now (we can hear it)?
static inline bool Combat_IsFiring(int other)
{
    auto const po = g_player[other].ps;
    return po->kickback_pic > 0 && po->curr_weapon != KNEE_WEAPON && po->curr_weapon != HANDREMOTE_WEAPON;
}

// ---- Perception -----------------------------------------------------------

// Who we know about, and who to fight. Sets bot->goalPlayer (ourselves: nobody)
// and t->seePlayer.
void BotCombat_Perceive(int snum, BotTick_t *t)
{
    auto const bot  = &botAI[snum];
    auto const c    = &botCombat[snum];
    auto const p    = g_player[snum].ps;
    auto const pSpr = &sprite[p->i];

    // Being hit: we know who did it (the direction, at least).
    int32_t const health = pSpr->extra;
    if (health < c->lastHealth)
    {
        int32_t const owner = actor[p->i].htowner;
        if ((unsigned)owner < MAXSPRITES && sprite[owner].picnum == APLAYER && Combat_IsEnemy(snum, sprite[owner].yvel))
        {
            c->hurtBy                        = sprite[owner].yvel;
            c->hurtTick                      = gameTick;
            c->noticed[c->hurtBy]            = gameTick;
            bot->lastSeenPlayerPos[c->hurtBy] = sprite[owner].xyz;
            bot->lastSeenSect[c->hurtBy]      = sprite[owner].sectnum;
            bot->lastSeenTick[c->hurtBy]      = gameTick;
        }
    }
    c->lastHealth = health;

    int32_t best = -1, bestScore = INT32_MIN, bestUnseen = 0;
    for (int32_t ALL_PLAYERS(other))
    {
        if (!Combat_IsEnemy(snum, other))
            continue;
        auto const    oSpr = &sprite[g_player[other].ps->i];
        int32_t const d    = max(FindDistance2D(oSpr->x - pSpr->x, oSpr->y - pSpr->y), 1);

        // Gunfire is heard (through walls too): we know about where it came from.
        if (d < COMBAT_HEAR_DIST && Combat_IsFiring(other))
        {
            c->noticed[other]              = gameTick;
            bot->lastSeenPlayerPos[other] = oSpr->xyz;
            bot->lastSeenSect[other]      = oSpr->sectnum;
            bot->lastSeenTick[other]      = gameTick;
        }

        // Line of sight: every tick for the one we fight, every other tick for the rest.
        bool const current = (other == c->target);
        if (!current && ((gameTick + snum + other) & 1))
            continue;
        if (!Combat_CanSee(snum, other))
            continue;

        // We notice what is in front of us, very close, or already known.
        int32_t const dAng  = klabs(G_GetAngleDelta(pSpr->ang, getangle(oSpr->x - pSpr->x, oSpr->y - pSpr->y)));
        bool const    known = gameTick - c->noticed[other] < COMBAT_MEMORY;
        if (!known && dAng > COMBAT_VIEW_HALF && d > COMBAT_FEEL_DIST)
            continue;
        int32_t const unseen          = gameTick - c->sighted[other];  // How long they were out of sight.
        c->noticed[other]              = gameTick;
        c->sighted[other]              = gameTick;
        bot->lastSeenPlayerPos[other] = oSpr->xyz;
        bot->lastSeenSect[other]      = oSpr->sectnum;
        bot->lastSeenTick[other]      = gameTick;

        // The closest, the one we already fight, the one shooting at us, and
        // the one we already face come first.
        int32_t score = -d;
        if (current)
            score += 1024;
        if (other == c->hurtBy && gameTick - c->hurtTick < 2 * REALGAMETICSPERSEC)
            score += 768;
        score -= dAng;
        if (score > bestScore)
            bestScore = score, best = other, bestUnseen = unseen;
    }

    if (best >= 0)
    {
        if (best != c->target || bestUnseen > REALGAMETICSPERSEC)
        {
            // A new target (or one we lost for a while): aim from scratch, react first.
            c->acquireTick   = gameTick;
            int32_t const r  = seed_krand(&bot->rand);
            c->reactUntil    = gameTick + BOT_MIN_REACTION_TIME + (r % (BOT_MAX_REACTION_TIME - BOT_MIN_REACTION_TIME + 1));
            c->aimErrAng     = ((r & 0x100) ? 1 : -1) * (24 + ((r >> 9) & 31));
            c->aimErrHoriz   = ((r & 0x8000) ? 1 : -1) * (4 + ((r >> 3) & 7));
        }
        c->target       = best;
        bot->goalPlayer = best;
        t->goalp        = g_player[best].ps;
        t->seePlayer    = true;
        return;
    }

    // Nobody in sight: keep hunting the last one while the memory is fresh.
    t->seePlayer = false;
    if (c->target >= 0 && Combat_IsEnemy(snum, c->target) && gameTick - bot->lastSeenTick[c->target] < COMBAT_HUNT_SECONDS * REALGAMETICSPERSEC)
    {
        bot->goalPlayer = c->target;
        t->goalp        = g_player[c->target].ps;
        return;
    }
    // Or someone we heard.
    int32_t heard = -1, heardDist = INT32_MAX;
    for (int32_t ALL_PLAYERS(other))
        if (Combat_IsEnemy(snum, other) && gameTick - c->noticed[other] < COMBAT_MEMORY && bot->lastSeenSect[other] >= 0)
        {
            int32_t const d = FindDistance2D(sprite[g_player[other].ps->i].x - pSpr->x, sprite[g_player[other].ps->i].y - pSpr->y);
            if (d < heardDist)
                heardDist = d, heard = other;
        }
    c->target       = heard;
    bot->goalPlayer = (heard >= 0) ? heard : snum;
    t->goalp        = g_player[bot->goalPlayer].ps;
}

// ---- Weapons --------------------------------------------------------------

static inline bool Combat_HasWeapon(DukePlayer_t const *p, int w)
{
    return p->gotweapon[w] && p->ammo_amount[w] > 0;
}

// How good a weapon is against a target this far away (0: don't use).
// Target state for weapon choice.
enum
{
    TGT_SHRUNK   = 1,  // Step on them; the shrinker is wasted.
    TGT_FROZEN   = 2,  // Any hit or kick shatters them; the freezer is wasted.
    TGT_STEROIDS = 4,  // Steroids undo a shrink.
};

static int32_t Combat_WeaponScore(DukePlayer_t const *p, int w, int32_t d, int tgt)
{
    if (w != KNEE_WEAPON && !Combat_HasWeapon(p, w))
        return 0;

    int32_t s = 0;
    switch (w)
    {
        case KNEE_WEAPON: s = (d < 640) ? 15 : 1; break;
        case PISTOL_WEAPON: s = 30; break;
        case SHOTGUN_WEAPON: s = (d < 1024) ? 95 : (d < 2048) ? 70 : (d < 3072) ? 40 : 15; break;
        case CHAINGUN_WEAPON: s = (d < 3072) ? 80 : 60; break;
        case RPG_WEAPON: s = (d < g_rpgBlastRadius + 384) ? 0 : (d < 3584) ? 100 : (d < 5120) ? 75 : 50; break;
        case DEVISTATOR_WEAPON: s = (d < (g_rpgBlastRadius >> 1) + 256) ? 0 : (d < 4096) ? 90 : 60; break;
        case GROW_WEAPON: s = (d < 3072) ? 85 : 60; break;
        case SHRINKER_WEAPON: s = (tgt & (TGT_SHRUNK | TGT_FROZEN | TGT_STEROIDS)) ? 0 : (d < g_shrinkerBlastRadius + 384) ? 0 : 60; break;
        case FREEZE_WEAPON: s = (tgt & (TGT_SHRUNK | TGT_FROZEN)) ? 0 : (d < 1024) ? 70 : (d < 2048) ? 50 : 20; break;
        case HANDBOMB_WEAPON: s = 5; break;
        default: s = 0; break;  // Tripbombs and the detonator are not fighting weapons.
    }
    // Low on ammo: use it while something better runs dry less.
    if (w != KNEE_WEAPON && p->ammo_amount[w] < 4)
        s = s * 3 / 4;
    return s;
}

static int32_t Combat_ChooseWeapon(DukePlayer_t const *p, int32_t d, int tgt)
{
    int32_t best = KNEE_WEAPON, bestScore = 0;
    for (int32_t w = 0; w < MAX_WEAPONS; w++)
    {
        int32_t s = Combat_WeaponScore(p, w, d, tgt);
        if (w == p->curr_weapon)
            s += 15;  // Switching takes time: only for something clearly better.
        if (s > bestScore)
            bestScore = s, best = w;
    }
    return best;
}

// Press the key for a weapon (now and then: a held key restarts the switch).
// The expander shares the shrinker's key: pressing it while holding the
// shrinker toggles to the expander.
static void Combat_SelectWeapon(int snum, int w, input_t *syn)
{
    auto const p = g_player[snum].ps;
    auto const c = &botCombat[snum];
    if (p->curr_weapon == w || gameTick - c->weaponTick < 8)
        return;
    int32_t key = w;
    if (w == GROW_WEAPON)
        key = SHRINKER_WEAPON;
    else if (w == SHRINKER_WEAPON && p->curr_weapon == SHRINKER_WEAPON)
        return;
    syn->bits |= (key + 1) << SK_WEAPON_BITS;
    c->weaponTick = gameTick;
}

// ---- Aiming and firing ----------------------------------------------------

static inline bool Combat_IsHitscan(int w)
{
    return w == PISTOL_WEAPON || w == SHOTGUN_WEAPON || w == CHAINGUN_WEAPON || w == GROW_WEAPON || w == KNEE_WEAPON;
}

static inline int32_t Combat_ProjectileSpeed(int w)
{
    return (w == SHRINKER_WEAPON) ? COMBAT_SHRINK_SPEED : COMBAT_RPG_SPEED;
}

// Where to aim at a player: their middle, where a projectile will meet them.
// Rockets: the floor at their feet, where we can see it (*floorShot).
static vec3_t Combat_AimPoint(int snum, int other, int weapon, bool *floorShot)
{
    auto const p   = g_player[snum].ps;
    auto const po  = g_player[other].ps;
    auto const spr = &sprite[po->i];
    vec3_t     aim = { spr->x, spr->y, Combat_SpriteMidZ(spr) - (5 << 8) };
    *floorShot     = false;

    if (Combat_IsHitscan(weapon) || weapon == HANDBOMB_WEAPON)
        return aim;

    int32_t const speed = Combat_ProjectileSpeed(weapon);
    vec3_t const  v     = trackVel[other];
    // Two rounds: time of flight to where they are, then to where they will be.
    int32_t ticks = FindDistance2D(spr->x - p->pos.x, spr->y - p->pos.y) / speed;
    for (int32_t k = 0; k < 2; k++)
    {
        ticks       = min(ticks, 24);
        vec3_t lead = { spr->x + v.x * ticks, spr->y + v.y * ticks, spr->z };
        ticks       = FindDistance2D(lead.x - p->pos.x, lead.y - p->pos.y) / speed;
    }
    ticks = min(ticks, 24);
    aim.x += v.x * ticks;
    aim.y += v.y * ticks;

    // (Devastator and the rest not at the feet: splash damage to a player is
    // measured from their eye, so a small blast at the feet does a whole band
    // less than a direct hit.)
    aim.z += v.z * ticks;

    // The RPG's blast is big enough: a rocket into the floor by their feet
    // does about what a direct hit does (the eye is inside its inner third),
    // and one that misses by a few hundred still hurts. One aimed at their
    // middle that misses flies on.
    if (weapon == RPG_WEAPON && sector[spr->sectnum].lotag != ST_2_UNDERWATER)
    {
        int16_t sect = spr->sectnum;
        updatesector(aim.x, aim.y, &sect);
        if (sect >= 0 && sector[sect].lotag != ST_2_UNDERWATER)
        {
            vec3_t const  floorAim = { aim.x, aim.y, ((sect == spr->sectnum) ? actor[po->i].floorz : getflorzofslope(sect, aim.x, aim.y)) - (2 << 8) };
            int32_t const dx = floorAim.x - p->pos.x, dy = floorAim.y - p->pos.y;
            int32_t const dxy = max(FindDistance2D(dx, dy), 64);
            // Only where the floor there is in our line of fire.
            hitdata_t hit = {};
            hitscan(&p->pos, p->cursectnum, scale(dx, 16384, dxy), scale(dy, 16384, dxy), scale(floorAim.z - p->pos.z, 16384, dxy), &hit, CLIPMASK1);
            if (hit.sprite == po->i || FindDistance2D(hit.x - floorAim.x, hit.y - floorAim.y) < 384)
            {
                *floorShot = true;
                return floorAim;
            }
        }
    }
    return aim;
}

#define COMBAT_MAXTURN 160  // Fastest turn while aiming, angle units per tick (about 840 degrees a second).

static void Combat_AimAndFire(int snum, BotTick_t *t, input_t *syn)
{
    auto const    bot   = &botAI[snum];
    auto const    c     = &botCombat[snum];
    auto const    p     = g_player[snum].ps;
    auto const    pSpr  = &sprite[p->i];
    auto const    other = bot->goalPlayer;
    auto const    po    = g_player[other].ps;
    auto const    oSpr  = &sprite[po->i];
    int32_t const w     = p->curr_weapon;
    int32_t const d     = t->gpDist;

    // The shot leaves after we move this tick, and hits after the target has
    // moved if it acts before us (players act in index order).
    bool   floorShot;
    vec3_t aim = Combat_AimPoint(snum, other, w, &floorShot);
    if (other < snum)
        aim.x += trackVel[other].x, aim.y += trackVel[other].y;
    vec3_t const eye = { p->pos.x + trackVel[snum].x, p->pos.y + trackVel[snum].y, p->pos.z };

    int32_t const aimAng   = getangle(aim.x - eye.x, aim.y - eye.y);
    int32_t const aimDist  = max(FindDistance2D(aim.x - eye.x, aim.y - eye.y), 64);
    int32_t const aimHoriz = 100 - scale(aim.z - eye.z, 8, aimDist) - fix16_to_int(p->q16horizoff);

    // Aim error: large when we first see them, settling within a few ticks;
    // a target crossing our view (or us strafing) keeps it from settling fully.
    int32_t const rvx     = trackVel[other].x - trackVel[snum].x, rvy = trackVel[other].y - trackVel[snum].y;
    int32_t const lateral = klabs(dmulscale14(rvx, -sintable[aimAng & 2047], rvy, sintable[(aimAng + 512) & 2047]));
    int32_t const angRate = scale(lateral, 326, aimDist);  // Angle units per tick the target sweeps across our view.
    c->aimErrAng          = c->aimErrAng * 3 / 4;
    c->aimErrHoriz        = c->aimErrHoriz * 3 / 4;
    if (bot->cycleCount & 1)
    {
        int32_t const r      = seed_krand(&bot->rand);
        int32_t const jitter = 1 + angRate / 2;
        c->aimErrAng += (r % (2 * jitter + 1)) - jitter;
        c->aimErrHoriz += ((r >> 8) % 3) - 1;
    }

    t->faceAngle = (aimAng + c->aimErrAng) & 2047;
    t->aimSnap   = true;
    int32_t const wantHoriz = clamp(aimHoriz + c->aimErrHoriz, HORIZ_MIN + 1, HORIZ_MAX - 1);
    syn->q16horz            = clamp(fix16_from_int(wantHoriz) - p->q16horiz, F16(-MAXHORIZ), F16(MAXHORIZ));
    syn->bits |= BIT(SK_AIMMODE);

    // Where we will point when the shot goes (the turn happens first).
    int32_t const turn     = clamp(G_GetAngleDelta(pSpr->ang, t->faceAngle), -COMBAT_MAXTURN, COMBAT_MAXTURN);
    int32_t const shotAng  = (pSpr->ang + turn) & 2047;
    int32_t const errAng   = klabs(G_GetAngleDelta(shotAng, aimAng));
    int32_t const errHoriz = klabs(fix16_to_int(p->q16horiz + syn->q16horz) - aimHoriz);
    // How far off a shot may be and still hit, as an angle at this distance:
    // hitscan within about 148 of their middle, projectiles 264 (with a margin).
    int32_t const tolAng   = max(scale(112, 326, aimDist), 2);
    int32_t const tolProj  = max(scale(200, 326, aimDist), 2);

    if (gameTick < c->reactUntil || (p->kickback_pic && w == HANDBOMB_WEAPON))
        return;

    // Frozen: a kick shatters them; shrunk: we step on them (movement does that).
    bool const frozen = (oSpr->pal == 1);
    bool const shrunk = (oSpr->yrepeat < 32);
    if (shrunk)
        return;
    // Close by and in front: a kick (it doesn't stop our gun).
    if (d < 704 && errAng <= tolAng + 32 && p->quick_kick == 0 && w != KNEE_WEAPON)
        syn->bits |= BIT(SK_QUICK_KICK);
    if (frozen)
        return;

    bool fire = false;
    switch (w)
    {
        case KNEE_WEAPON: fire = d < 704 && errAng <= tolAng + 32; break;
        // Hitscan: the shot spreads 16 either way (none for a pistol on target).
        case PISTOL_WEAPON:
        case GROW_WEAPON: fire = errAng <= tolAng + 8 && errHoriz <= 10; break;
        case CHAINGUN_WEAPON: fire = errAng <= tolAng + 12 && errHoriz <= 10; break;
        case SHOTGUN_WEAPON: fire = d < 3072 && errAng <= tolAng + 16 && errHoriz <= 12; break;
        case RPG_WEAPON:
        case DEVISTATOR_WEAPON:
        case FREEZE_WEAPON:
        case SHRINKER_WEAPON:
        {
            // Close enough to the lead point (rockets splash), and the first
            // thing in our line of fire far enough away not to hurt us. Into
            // the floor by their feet: a few hundred off still does well (but
            // a pitch error moves the blast along the line).
            if (floorShot ? (errAng > max(scale(400, 326, aimDist), 2) + 4 || errHoriz > 6) : (errAng > tolProj + 4 || errHoriz > 12))
                break;
            hitdata_t     hit  = {};
            int32_t const zvel = fix16_to_int(F16(100) - (p->q16horiz + syn->q16horz) - p->q16horizoff) * 2048;
            hitscan(&p->pos, p->cursectnum, sintable[(shotAng + 512) & 2047], sintable[shotAng], zvel, &hit, CLIPMASK1);
            int32_t const safe = (w == RPG_WEAPON)          ? g_rpgBlastRadius + 256
                                 : (w == DEVISTATOR_WEAPON) ? (g_rpgBlastRadius >> 1) + 256
                                 : (w == SHRINKER_WEAPON)   ? g_shrinkerBlastRadius + 256
                                                            : 1024;  // Freezer blasts bounce back.
            // Where it goes off: the first thing in the line of fire, or
            // sooner where the target runs into it (where we led them). We
            // keep moving while it flies, and what we close on it counts
            // against us (running at them, we would run into our own blast).
            int32_t const hx = hit.x - p->pos.x, hy = hit.y - p->pos.y;
            int32_t       impact = max(FindDistance2D(hx, hy), 1);
            if (hit.sprite == po->i)
                impact = min(impact, aimDist);
            int32_t const closing = max((trackVel[snum].x * hx + trackVel[snum].y * hy) / max(FindDistance2D(hx, hy), 1), 0);
            fire                  = impact - closing * (impact / Combat_ProjectileSpeed(w)) >= safe;
            // The rocket leaves FireDelay ticks after the press, from where we
            // have run to by then (100 units a tick: past a corner or a door
            // frame): the same line from there must be clear as well.
            if (fire && (w == RPG_WEAPON || w == DEVISTATOR_WEAPON))
            {
                int32_t const delay = PWEAPON(snum, w, FireDelay);
                vec3_t        from  = { p->pos.x + trackVel[snum].x * delay, p->pos.y + trackVel[snum].y * delay, p->pos.z };
                int16_t       sect  = p->cursectnum;
                updatesector(from.x, from.y, &sect);
                if (sect < 0)
                    fire = false;
                else
                {
                    hitdata_t later = {};
                    hitscan(&from, sect, sintable[(shotAng + 512) & 2047], sintable[shotAng], zvel, &later, CLIPMASK1);
                    if (later.sprite != po->i && FindDistance2D(later.x - from.x, later.y - from.y) < safe)
                        fire = false;
                }
            }
            // A rocket that blows up far from them (a railing, a corner in
            // between) is wasted.
            if (w == RPG_WEAPON && hit.sprite != po->i && FindDistance2D(hit.x - aim.x, hit.y - aim.y) > 1024)
                fire = false;
            if (fire && (w == RPG_WEAPON || w == DEVISTATOR_WEAPON))
                c->shotTick = gameTick, c->shotAng = shotAng, c->shotHoriz = fix16_to_int(p->q16horiz + syn->q16horz);
            if (fire)  // hit: 0 wall or floor, 1 the target, 2 another sprite
                BotDebug_NoteShot(snum, w, impact, aimDist, d, hit.sprite == po->i ? 1 : hit.sprite >= 0 ? 2 : 0, closing);
            break;
        }
        case HANDBOMB_WEAPON: fire = d > 1024 && d < 3072 && errAng < 64 && !(seed_krand(&bot->rand) & 7); break;
        default: break;
    }
    if (fire)
        syn->bits |= BIT(SK_FIRE);
}

// ---- The fight --------------------------------------------------------------

// Range we like to fight at with a weapon.
static void Combat_WeaponRange(int w, int32_t *minD, int32_t *maxD)
{
    switch (w)
    {
        case SHOTGUN_WEAPON: *minD = 256, *maxD = 1024; break;
        case CHAINGUN_WEAPON: *minD = 384, *maxD = 2304; break;
        case RPG_WEAPON: *minD = g_rpgBlastRadius + 384, *maxD = 3072; break;
        case DEVISTATOR_WEAPON: *minD = (g_rpgBlastRadius >> 1) + 512, *maxD = 3584; break;
        case GROW_WEAPON: *minD = 384, *maxD = 2560; break;
        case SHRINKER_WEAPON: *minD = g_shrinkerBlastRadius + 512, *maxD = 2560; break;
        case FREEZE_WEAPON: *minD = 384, *maxD = 1536; break;
        case KNEE_WEAPON: *minD = 0, *maxD = 384; break;
        default: *minD = 512, *maxD = 3072; break;
    }
}

void BotCombat_Fight(int snum, BotTick_t *t, input_t *syn)
{
    auto const p    = g_player[snum].ps;
    auto const pSpr = &sprite[p->i];

    if (!t->seePlayer)
        return;

    spritetype const *oSpr   = t->gpSpr;
    bool const        shrunk = oSpr->yrepeat < 32;
    int32_t const     d      = t->gpDist;

    Combat_AimAndFire(snum, t, syn);

    // Shrunk or frozen: run at them (to step on them, or to kick).
    if (shrunk || oSpr->pal == 1)
    {
        t->combatFlags |= BOT_COMBAT_STOMP;
        t->combatMove = true;
        int32_t const dist = max(t->gpDist, 1);
        syn->fvel += scale(oSpr->x - pSpr->x, BOT_MAXSPEED, dist);
        syn->svel += scale(oSpr->y - pSpr->y, BOT_MAXSPEED, dist);
        return;
    }

    // Keep to the weapon's range. Too far: navigation takes us closer (or to
    // the item we want); in range, or too close: we move ourselves.
    int32_t minD, maxD;
    Combat_WeaponRange(p->curr_weapon, &minD, &maxD);
    t->moveFlags |= BOT_MOVE_STRAFE;
    if (t->prioritizeItems || d > maxD)
        return;  // Navigation moves us; we strafe on top.

    t->combatMove = true;
    if (d < minD)
    {
        // Back off, straight away from them (the ledge guard keeps us on safe ground).
        int32_t const dist = max(d, 1);
        syn->fvel += scale(pSpr->x - oSpr->x, BOT_MAXSPEED, dist);
        syn->svel += scale(pSpr->y - oSpr->y, BOT_MAXSPEED, dist);
    }
}

// Strafing (across the line to the target) and dodging projectiles.
void BotCombat_Evade(int snum, BotTick_t *t, input_t *syn)
{
    auto const bot  = &botAI[snum];
    auto const c    = &botCombat[snum];
    auto const p    = g_player[snum].ps;
    auto const pSpr = &sprite[p->i];

    // Dodge enemy projectiles coming at us: step aside from their line.
    for (int32_t spr = headspritestat[STAT_PROJECTILE]; spr >= 0; spr = nextspritestat[spr])
    {
        auto const s = &sprite[spr];
        switch (tileGetMapping(s->picnum))
        {
            case RPG__:
            case FREEZEBLAST__:
            case SHRINKSPARK__: break;
            default: continue;
        }
        if (s->owner == p->i || s->xvel <= 0)
            continue;
        // Closest approach within the next 12 ticks.
        int32_t const vx = mulscale14(s->xvel, sintable[(s->ang + 512) & 2047]) >> 1;
        int32_t const vy = mulscale14(s->xvel, sintable[s->ang & 2047]) >> 1;
        int32_t const rx = pSpr->x - s->x, ry = pSpr->y - s->y;
        int64_t const vv = (int64_t)vx * vx + (int64_t)vy * vy;
        if (vv == 0)
            continue;
        int64_t const along = (int64_t)rx * vx + (int64_t)ry * vy;
        if (along <= 0 || along > vv * 12)
            continue;  // Going away from us, or too far off still.
        int64_t const cross = (int64_t)rx * vy - (int64_t)ry * vx;
        // Miss distance squared = cross^2 / vv: dodge if under ~ 400 units (splash).
        if (cross * cross > (int64_t)400 * 400 * vv)
            continue;
        // Step away from its line, to the side we are already on.
        int32_t const side = (cross >= 0) ? 1 : -1;
        int32_t const len  = max(FindDistance2D(vx, vy), 1);
        syn->fvel += scale(vy * side, BOT_MAXSPEED, len);
        syn->svel += scale(-vx * side, BOT_MAXSPEED, len);
        t->dodging = true;
    }

    // From here on BOT_MOVE_STRAFE says we did strafe (the ledge guard then
    // checks the whole move): cleared wherever we don't.
    if (!(t->moveFlags & BOT_MOVE_STRAFE) || !t->seePlayer)
    {
        t->moveFlags &= ~BOT_MOVE_STRAFE;
        return;
    }

    // On top of navigation: only on a plain walk (a door, lift, jump or ladder
    // needs the path as it is).
    if (!t->combatMove)
    {
        auto const bp = &botPaths[snum];
        if (!p->on_ground || !bp->valid || bp->cur >= bp->len)
        {
            t->moveFlags &= ~BOT_MOVE_STRAFE;
            return;
        }
        auto const wp = &bp->wp[bp->cur];
        if (wp->linkType != NL_WALK || (wp->linkFlags & (NLF_DOOR | NLF_LIFT | NLF_BREAK | NLF_DAMAGE)))
        {
            t->moveFlags &= ~BOT_MOVE_STRAFE;
            return;
        }
    }

    // Switch strafe direction now and then, at random (hard to predict).
    if (gameTick >= c->strafeUntil)
    {
        int32_t const r = seed_krand(&bot->rand);
        if (r & 1)
            c->strafeDir = -c->strafeDir;
        c->strafeUntil = gameTick + 8 + ((r >> 1) % 28);
    }

    int32_t const toTarget = getangle(t->gpSpr->x - pSpr->x, t->gpSpr->y - pSpr->y);
    // A wall close on the side we strafe to, and clearly more room on the other:
    // turn round. Walls close on both sides (a corridor): no strafing on top
    // of navigation.
    {
        int32_t const here  = BotPath_FeelerDist(snum, (toTarget + c->strafeDir * 512) & 2047, 512);
        int32_t const there = (here < 256) ? BotPath_FeelerDist(snum, (toTarget - c->strafeDir * 512) & 2047, 512) : 0;
        if (here < 256 && there >= here + 128)
            c->strafeDir = -c->strafeDir, c->strafeUntil = gameTick + 12;
        else if (here < 256 && !t->combatMove)
        {
            t->moveFlags &= ~BOT_MOVE_STRAFE;
            return;
        }
    }
    int32_t const side  = (toTarget + c->strafeDir * 512) & 2047;
    int32_t const speed = t->combatMove ? BOT_MAXSPEED : BOT_MAXSPEED / 2;  // On top of navigation: less.
    syn->fvel += mulscale14(sintable[(side + 512) & 2047], speed);
    syn->svel += mulscale14(sintable[side], speed);

    // Now and then a hop, where one in any direction lands on safe ground.
    if (t->gpDist > 512 && sector[pSpr->sectnum].lotag != ST_2_UNDERWATER && p->on_ground && !(seed_krand(&bot->rand) % 90))
    {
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

void BotCombat_Inventory(int snum, BotTick_t *t, input_t *syn)
{
    auto const    c  = &botCombat[snum];
    auto const    p  = g_player[snum].ps;
    int32_t const hp = sprite[p->i].extra;

    // Weapon: for the target in sight, else for the one we hunt, else for any
    // fight. Not while navigation wants a weapon to blow open a wall.
    if ((t->navWeapon < 0 || t->seePlayer) && !t->blastWeaponSwitch)
    {
        if ((botAI[snum].cycleCount & 3) == 0)
        {
            int32_t const other  = botAI[snum].goalPlayer;
            bool const    target = (other != snum);
            int           tgt    = 0;
            if (target)
            {
                auto const os = &sprite[g_player[other].ps->i];
                int32_t const steroids = g_player[other].ps->inv_amount[GET_STEROIDS];
                tgt = ((os->yrepeat < 32) ? TGT_SHRUNK : 0) | ((os->pal == 1) ? TGT_FROZEN : 0) | ((steroids > 0 && steroids < 400) ? TGT_STEROIDS : 0);
            }
            c->wantWeapon = Combat_ChooseWeapon(p, target ? t->gpDist : 1536, tgt);
        }
        if (c->wantWeapon >= 0 && c->wantWeapon != p->curr_weapon && c->wantWeapon != KNEE_WEAPON && Combat_HasWeapon(p, c->wantWeapon))
        {
            // A switch waits for the gun's firing cycle to end: stop firing.
            syn->bits &= ~BIT(SK_FIRE);
            if (p->kickback_pic == 0)
                Combat_SelectWeapon(snum, c->wantWeapon, syn);
        }
    }

    // The medkit heals only what is missing, so use it when hurt.
    if (p->inv_amount[GET_FIRSTAID] > 0 && (hp < 60 || (hp < 90 && !t->seePlayer)) && (botAI[snum].cycleCount & 15) == 0)
        syn->bits |= BIT(SK_MEDKIT);

    // Steroids: to get away when weak, or to close in when we only have our boot.
    if (t->seePlayer && p->inv_amount[GET_STEROIDS] >= 400 && (hp < 40 || p->curr_weapon == KNEE_WEAPON) && (botAI[snum].cycleCount & 15) == 0)
        syn->bits |= BIT(SK_STEROIDS);
}
