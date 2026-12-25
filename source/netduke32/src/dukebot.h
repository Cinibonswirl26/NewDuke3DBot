#ifndef DUKEBOT_H
#define DUKEBOT_H

#include "build.h"
#include "player.h"

#define BOT_DEBUG              0
#define BOT_MAXSPEED           2880  // Same as a running human (MAXVEL rotated into world space).
#define BOT_SEEK_GIVEUP        150
#define BOT_SEEK_LOOKFORBETTER 30
#define BOT_MIN_RESPAWN_TIME   30
#define BOT_MAX_RESPAWN_TIME   90
#define BOT_MIN_REACTION_TIME  4
#define BOT_MAX_REACTION_TIME  10

enum BotMoveFlags
{
    BOT_MOVE_STRAFE  = (1 << 0),  // Strafing back and forth.
    BOT_MOVE_JUMP    = (1 << 1),  // Jump. Self-explanatory.
    BOT_MOVE_CROUCH  = (1 << 2),  // Crouch. Also self-explanatory.
    BOT_MOVE_USE     = (1 << 3),  // Press open/use on walls/sectors.
    BOT_MOVE_ASCEND  = (1 << 4),  // Ascend with jetpack, or in water.
    BOT_MOVE_DESCEND = (1 << 5),  // Descend with jetpack, or in water.
};

enum BotCombatFlags
{
    BOT_COMBAT_MELEE = (1 << 0),  // Melee, ignore walls, & items farther than target. Don't dodge or jump if touching target.
    BOT_COMBAT_STOMP = (1 << 1),  // Stomping shrunken or frozen target, ignore everything else.
};

typedef struct
{
    vec3_t  goalPos, lastSeenPlayerPos[MAXPLAYERS];
    int32_t moveCount, cycleCount, seekSpriteFailCount, seekSpriteCooldown, waterSubmergeTime, respawnTime, reactionTime;
    int32_t goalSprite, goalSpriteScore, lastGoalSprite;
    int32_t goalPlayer;
    int32_t rand;
    int32_t roamNode;   // Nav node we wander to when there is nothing better to do.
    int32_t roamUntil;  // gameTick until which we roam instead of hunting (target unreachable).
    int32_t patrolUntil;               // gameTick at which we pick a new patrol spot.
    int32_t confinedUntil;             // gameTick until which we patrol only what we can reach (shut in, DukeBot_ChoosePatrol).
    uint8_t shutIn;                    // Behind a shut lock that opens only from its other side (set by the patrol choice): look again soon.
    // Sectors of patrol spots that a plan found no way to, each left alone until its tick: a secret we cannot get to
    // scores highest every time (E1L4: one bot planned to the same one seven times, standing a few seconds each time).
    int16_t roamFailSect[8];
    int32_t roamFailUntil[8];
    uint8_t roamFailNext;
    // Things we stood on and did not get, each left alone until its tick: out of sight in a niche (E2L7's chaingun 160),
    // or more than a player's reach under a walkway (the game takes height into the pickup distance).
    int16_t noTakeSprite[4];
    int16_t noTakePic[4];  // What it was: sprite numbers are used again.
    int32_t noTakeUntil[4];
    uint8_t noTakeNext;
    int32_t phaseUntil, exploreUntil;  // Collect/explore phase switching.
    int32_t lastSeenTick[MAXPLAYERS];  // When we last saw each player (we only hunt players we have seen).
    int16_t lastSeenSect[MAXPLAYERS];
    int32_t itemsPicked;
    int32_t statSeeTicks, statFireTicks;  // Test report only: ticks with an enemy in sight, and firing at one. Never read by decisions.
    uint8_t active;
} DukeBotAI_t;

extern int32_t     botNameSeed;
extern DukeBotAI_t botAI[MAXPLAYERS];
//extern input_t botInput[MAXPLAYERS];

void DukeBot_ResetAll();
void DukeBot_Activate(int32_t playerNum);
void DukeBot_GetInput(int snum, input_t *syn);

#endif  // DUKEBOT_H