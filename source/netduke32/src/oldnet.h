#ifndef OLDNET_H
#define OLDNET_H

#include "build.h"
#include "player.h"
#include "sync.h"

#ifdef OLDNET_CPP_
#define OLDNET_EXTERN
#else
#define OLDNET_EXTERN extern
#endif

#define GAMETICK_CURRENT (gameTick & (MOVEFIFOSIZ - 1))
#define GAMETICK_LAST ((gameTick - 1) & (MOVEFIFOSIZ - 1))
#define GAMETICK_PREDICT (predictTick & (MOVEFIFOSIZ - 1))

// Player settings that affect the simulation (weapon switching, weapon order, team, etc).
// These travel inside the input stream so every peer applies them on the exact same tick.
struct playerSettings_t
{
    uint8_t autoAim, weaponSwitch, color, team;
    uint8_t wchoice[MAX_WEAPONS];
};
#define PLAYERSETTINGS_PACKETSIZE (4 + MAX_WEAPONS)

struct tickData_t  // Input data, sync data, etc
{
    input_t playerInput[MAXPLAYERS];  // Player input for this tick.

    // Settings change a player made on this tick. Only valid if playerInput[player].extbits has EXTBIT_SETTINGS set.
    // This is a ring buffer, so the slot is stale otherwise and must not be read.
    playerSettings_t settings[MAXPLAYERS];

    int32_t unlagTick[MAXPLAYERS];  // Tick that's being observed by the player while predicting this tick.
    vec3_t  unlagPos[MAXPLAYERS];   // Player position for this tick. Used for unlagged.
    int16_t unlagSect[MAXPLAYERS];  // Player sector for this tick. Used for unlagged.

    int8_t syncData[MAX_SYNC_TYPES];  // Sync CRCs.
};
OLDNET_EXTERN tickData_t g_tickData[MOVEFIFOSIZ];

OLDNET_EXTERN vec3_t unlagOldPos[MAXPLAYERS]; // Old positions of players for unlag checks
OLDNET_EXTERN int16_t unlagOldSect[MAXPLAYERS]; // Old sectors of players for unlag checks

struct votedata_t
{
    int32_t dmflags;
    int8_t starter = -1, level = -1, episode = -1;
    int8_t yes_votes;
    int8_t gametype, skill;
};
OLDNET_EXTERN votedata_t vote;

extern int quittimer;
extern int lastpackettime;
extern int mymaxlag, otherminlag, bufferjitter;

extern int sendTick;
extern int gameTick;

OLDNET_EXTERN input_t netInput;

//OLDNET_EXTERN PredictBackup_t predictBackup[MOVEFIFOSIZ];

void faketimerhandler(void);
void Net_HandleInput(void);
void Net_GetPackets(void);
void Net_ParsePackets(void);
void Net_SendQuit(void);
void Net_ResetLocalSettings(void);                    // Drops any queued settings changes. Called when the tick FIFO is cleared.
void Net_ApplyPlayerSettings(int playerNum, const playerSettings_t &settings);  // Called by the simulation.
void Net_SendVersion(void);
void Net_SendFragLimit(void);
void Net_SendPlayerName(void);
void Net_SendUserMapName(void);
void Net_EndOfLevel(bool secret);
void Net_EnterMessage(void);

void Net_InitiateVote();
void Net_CancelVote();

void Net_ClearFIFO(void);
void Net_CheckPlayerQuit(int i);

void Unlag_SetState(int playerNum, int state);

#endif
