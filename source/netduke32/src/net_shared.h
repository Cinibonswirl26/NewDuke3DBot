//-------------------------------------------------------------------------
/*
Copyright (C) 1996, 2003 - 3D Realms Entertainment
Copyright (C) 2000, 2003 - Matt Saettler (EDuke Enhancements)
Copyright (C) 2004, 2007 - EDuke32 developers
Copyright (C) 2023, 2026 - Jordon Moss (Aka. StrikerTheHedgefox)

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

#ifndef _NET_SHARED_H
#define _NET_SHARED_H

#include "build.h"
#include "enet.h"

#ifdef NETSHARED_CPP_
#define NETSHARED_EXTERN
#else
#define NETSHARED_EXTERN extern
#endif

#define TIMERUPDATESIZ 32

// Forward Declarations
struct playerSettings_t;  // Defined in net_tick.h.
struct tickData_t;        // Defined in net_tick.h.
// ---------------------------------

enum NetMode_t
{
    NET_OFFLINE,
    NET_SERVER,
    NET_CLIENT,
};

enum NetChannel_t
{
    NETCHAN_CONNECTINFO,  // Connection info packets (Client Info / Server Initial Settings).
    NETCHAN_GAME,         // Gamesim packets (Player Inputs, Gamestate Data).
    NETCHAN_SERVERDATA,   // Server data packets (fraglimits, etc).
    NETCHAN_CLIENTDATA,   // Client data packets that should be redistributed to all.
    NETCHAN_CHAT,         // Chat packets
    NETCHAN_MAX
};

// KEEPINSYNC: g_disconnectReasons in net_shared.cpp
enum NetDisconnect_t
{
    DISC_UNKNOWN,
    DISC_VERSION_MISMATCH,
    DISC_WRONG_PASSWORD,
    DISC_INVALID,
    DISC_SERVER_QUIT,
    DISC_SERVER_FULL,
    DISC_SERVER_NOJOIN,
    DISC_CLIENT_QUIT,
    DISC_CLIENT_TIMEOUT,
    DISC_KICKED,
    DISC_BANNED,
};
extern const char *g_disconnectReasons[];

enum DukePacket_t
{
    PACKET_TYPE_MASTER_TO_SLAVE,
    PACKET_TYPE_SLAVE_TO_MASTER,
    PACKET_TYPE_CLIENT_INFO,

    PACKET_TYPE_VERSION,

    /* don't change anything above this line */

    PACKET_TYPE_MESSAGE,

    PACKET_TYPE_NEW_GAME,
    PACKET_TYPE_RTS,
    PACKET_TYPE_MENU_LEVEL_QUIT,
    PACKET_TYPE_PLAYER_NAME,
    PACKET_TYPE_INIT_SETTINGS,

    PACKET_TYPE_USER_MAP,

    PACKET_TYPE_MAP_VOTE,
    PACKET_TYPE_MAP_VOTE_INITIATE,
    PACKET_TYPE_MAP_VOTE_CANCEL,

    PACKET_TYPE_LOAD_GAME,
    PACKET_TYPE_NULL_PACKET,
    PACKET_TYPE_PLAYER_READY,
    PACKET_TYPE_FRAGLIMIT_CHANGED,
    PACKET_TYPE_TIMELIMIT_CHANGED,
    PACKET_TYPE_EOL,
    PACKET_TYPE_PING,
    PACKET_END,  // Should remain last in list.
};

struct netNode_t
{
    ENetPeer *peer;
    int       playerIdx;
    bool      gotInfo;
    bool      quitQueued;  // SK_GAMEQUIT for this node's player is already in the tick stream (sent by them, or injected by us). Ignore further input from them.
};
NETSHARED_EXTERN netNode_t g_netNodes[MAXPLAYERS];
#define ALL_NODES(node) node = 0; node < MAXPLAYERS; node++

struct votedata_t
{
    int32_t dmflags;
    int8_t  starter = -1, level = -1, episode = -1;
    int8_t  yes_votes;
    int8_t  gametype, skill;
};
NETSHARED_EXTERN votedata_t vote;

NETSHARED_EXTERN int g_netMode;
NETSHARED_EXTERN int32_t g_maxPlayers;
NETSHARED_EXTERN int32_t g_myNetNodeIdx;
NETSHARED_EXTERN bool g_netGotInitialSettings;  // True if we got PACKET_TYPE_INIT_SETTINGS from the host.
NETSHARED_EXTERN bool g_netDedicated;

extern char g_netAddress[130];
extern enet_uint16 g_netPort;
extern ENetHost *g_netHost;
extern ENetPeer *g_serverPeer;

extern int quittimer;
extern int lastpackettime;
extern int mymaxlag, otherminlag, bufferjitter;

int32_t getNodeIndexFromPeer(ENetPeer *peer);

void Net_Initialize();  // Handles initialization of ENet, and gathers initial players.
void Net_Deinitialize();
void Net_ResetToSinglePlayer();

void Net_ParsePackets();

// Shared functions
void Net_WaitForPlayers();
void Net_ApplyConfigWeaponChoice(int playerNum);  // Writes ud.wchoice straight into the player. Only safe while nothing is simulating (join time, offline level start).
void Net_QueuePlayerOptions(const int32_t *newWchoice = NULL);  // Queues a settings change, applied on a tick boundary on all peers.
void Net_Disconnect(bool showScores);
void Net_EnterMessage(void);
void Net_SendRTS(int ridiculeNum);
void Net_SendRTSText(int ridiculeNum);
void Net_SendUserMapName(void);

void Net_InitiateVote();
void Net_CancelVote();
void Net_SubmitMapVote(bool vote_yes);

void Net_ResetLocalSettings(void); // Drops any queued settings changes. Called when the tick FIFO is cleared.
void Net_ApplyPlayerSettings(int playerNum, const playerSettings_t &settings);  // Called by the simulation.

void Net_SendQuit(void);
void Net_CheckPlayerQuit(int i);

void Net_SendLoadGame();

void Net_HandleInput(void);
void Net_GetPackets(void);
void Net_ClearFIFO(void);

// Client functions
void Net_SendPlayerName(void);

// Server Functions
void Net_SendNewGame(uint32_t flags);
void Net_SendFragLimit(void);
void Net_SendTimeLimit(void);
void Net_QueuePlayerQuit(int node);  // Puts SK_GAMEQUIT for a node's player into the tick stream. Use for any in-game disconnect, timeout or kick.
void Net_EndOfLevel(bool secret);

#endif