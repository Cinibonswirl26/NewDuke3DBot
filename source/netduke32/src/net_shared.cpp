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
#define NETSHARED_CPP_

#include "duke3d.h"

char        g_netAddress[130];
ENetAddress g_netENetAddress;
enet_uint16 g_netPort = 23513;

ENetHost *g_netHost    = NULL;
ENetPeer *g_serverPeer = NULL;

static bool g_netHostLeft = false;  // The host's SK_GAMEQUIT was parsed. Handled by Net_ClientGetPackets once it's safe to tear down ENet.

static int  g_chatPlayer = -1;
static char recbuf[180];

int netQuitSend = 0;
int quittimer   = 0;

int lastpackettime = 0;
int mymaxlag, otherminlag, bufferjitter = 1;

// KEEPINSYNC: NetDisconnect_t in net_shared.h.
const char* g_disconnectReasons[] = {
    "Unknown Reason",
    "Version Mismatch",
    "Wrong Password",
    "Invalid Packet",
    "Server Shutdown",
    "Server Full",
    "In-Game Joining Unsupported",
    "Client Quit",
    "Client Timeout",
    "Kicked",
    "Banned",
};

int32_t getNodeIndexFromPeer(ENetPeer *peer)
{
    return (int32_t)(intptr_t)peer->data;
}

static int32_t getNodeIndexFromPlayerNum(int playerNum)
{
    for (int ALL_NODES(node))
    {
        if (g_netNodes[node].playerIdx == playerNum)
            return node;
    }

    return -1;
}


// Find free player number. Returns -1 if none found.
static int32_t findFreePlayerNum()
{
    for (int pNum = 0; pNum < MAXPLAYERS; pNum++)
    {
        // In the future, implement a setting that lets bots permanently occupy a slot.
        if (!g_player[pNum].isBot && g_player[pNum].connected)
            continue;

        return pNum;
    }

    return -1;
}

static void sendPacketToClient(int node, int channel, uint8_t *data, int length, ENetPacketFlag flags)
{
    if (node < 0 || data == NULL || length == 0 || length >= (int)sizeof(packbuf) || g_netNodes[node].peer == NULL || g_netMode != NET_SERVER)
        return;

    enet_peer_send(g_netNodes[node].peer, channel, enet_packet_create(data, length, flags));
}

static void sendPacketToAll(int channel, uint8_t *data, int length, ENetPacketFlag flags)
{
    if (data == NULL || length == 0 || length >= (int)sizeof(packbuf) || g_netMode != NET_SERVER)
        return;

    if (channel == NETCHAN_CLIENTDATA)
        data[length++] = 0;

    enet_host_broadcast(g_netHost, channel, enet_packet_create(data, length, flags));
}

static void sendPacketToAll_NoModify(int channel, uint8_t *data, int length, ENetPacketFlag flags)
{
    if (data == NULL || length == 0 || length >= (int)sizeof(packbuf) || g_netMode != NET_SERVER)
        return;

    enet_host_broadcast(g_netHost, channel, enet_packet_create(data, length, flags));
}

static void sendPacketToServer(int channel, uint8_t *data, int length, ENetPacketFlag flags)
{
    if (data == NULL || length == 0 || length >= (int)sizeof(packbuf) || g_netMode != NET_CLIENT)
        return;

    if (channel == NETCHAN_CLIENTDATA)
        data[length++] = g_myNetNodeIdx;

    enet_peer_send(g_serverPeer, channel, enet_packet_create(data, length, flags));
}

static void sendPacketClientOrServer(int channel, uint8_t *data, int length, ENetPacketFlag flags)
{
    if (g_netMode == NET_SERVER)
        sendPacketToAll(channel, data, length, flags);
    else if (g_netMode == NET_CLIENT)
        sendPacketToServer(channel, data, length, flags);
}

static int32_t findFreeNode()
{
    for (int ALL_NODES(nodeIdx))
    {
        if (!g_netDedicated && nodeIdx == 0)  // If not dedicated, skip node 0 since it's occupied.
            continue;

        if (g_netNodes[nodeIdx].peer == NULL)
            return nodeIdx;
    }

    return -1;
}

// Handles closing of player network nodes.
static void Net_CloseNode(int node)
{
    if (node < 0 || node >= MAXPLAYERS)
        return;

    // A node that never sent its client info has no player (playerIdx is still 0, which is the host), so leave players alone.
    if (g_netNodes[node].gotInfo)
    {
        g_player[g_netNodes[node].playerIdx].connected = 0;
        numplayers--;
    }

    g_netNodes[node].peer = NULL;
}


// In-game disconnect handling (server only).
//
// A player must never be removed the moment we notice they're gone, because that happens at a different point in the simulation on every peer.
// Instead we put SK_GAMEQUIT into that player's input stream. It travels to everyone in the master packet like any other input,
// and Net_CheckPlayerQuit removes the player when the simulation reaches that tick, which is the same tick on every peer.
//
// Do not call Net_CloseNode in-game. It changes connected/numplayers immediately, which stalls the master loop and desyncs.
void Net_QueuePlayerQuit(int node)
{
    if (g_netMode != NET_SERVER || node < 0 || node >= MAXPLAYERS)
        return;

    netNode_t &n = g_netNodes[node];
    if (n.quitQueued || !n.gotInfo)
        return;

    const int playerNum = n.playerIdx;
    if (playerNum < 0 || playerNum >= MAXPLAYERS || playerNum == myconnectindex || !g_player[playerNum].connected)
        return;

    n.quitQueued = true;
    n.peer       = NULL;  // Nothing else will arrive from this peer, and nothing should be sent to it.

    // Synthesize the input they would have sent. This is the tick the master loop is waiting on for this player.
    const int32_t tickNum = g_player[playerNum].inputTick;
    tickData_t   *tick    = &g_tickData[tickNum & (MOVEFIFOSIZ - 1)];

    tick->playerInput[playerNum]         = {};
    tick->playerInput[playerNum].bits    = BIT(SK_GAMEQUIT);
    tick->unlagTick[playerNum]           = gameTick;

    g_player[playerNum].inputTick++;

    LOG_F(INFO, "Player %d (node %d) left. Queued SK_GAMEQUIT for tick %d.", playerNum, node, tickNum);
}

// Asks every connected peer to disconnect, and gives ENet a moment to actually put it on the wire.
// enet_peer_disconnect_later (rather than enet_peer_disconnect) lets packets that are already queued go out first.
// That matters: our own SK_GAMEQUIT input, or the host's final master packet carrying the quit tick, may still be waiting to be sent.
static void Net_DisconnectPeersAndWait(enet_uint32 reason, uint32_t timeoutMs)
{
    if (g_netHost == NULL)
        return;

    if (g_netMode == NET_SERVER)
    {
        for (size_t i = 0; i < g_netHost->peerCount; ++i)
        {
            ENetPeer *peer = &g_netHost->peers[i];

            // Only disconnect active peers (skip disconnected or uninitialized slots)
            if (peer->state == ENET_PEER_STATE_CONNECTED)
                enet_peer_disconnect_later(peer, reason);
        }
    }
    else if (g_serverPeer != NULL)
    {
        enet_peer_disconnect_later(g_serverPeer, reason);
    }

    const uint32_t startTime = timerGetTicks();
    ENetEvent      event;

    while ((uint32_t)(timerGetTicks() - startTime) < timeoutMs)
    {
        bool anyActive = false;
        for (size_t i = 0; i < g_netHost->peerCount; ++i)
            if (g_netHost->peers[i].state != ENET_PEER_STATE_DISCONNECTED)
                anyActive = true;

        if (!anyActive)
            break;

        // Service the host so queued packets are sent and disconnects are acknowledged. Nothing received now matters.
        while (enet_host_service(g_netHost, &event, 10) > 0)
        {
            if (event.type == ENET_EVENT_TYPE_RECEIVE)
                enet_packet_destroy(event.packet);
        }
    }
}

// Both shutdowns wait on peer *state*, not on a DISCONNECT event. A peer that never finished connecting (or was already reset)
// never produces that event, so waiting for one just burns the whole timeout. The helper returns as soon as no peer is active.
static void Net_ServerShutdown()
{
    if (g_netMode != NET_SERVER || !g_netHost)
        return;

    Net_DisconnectPeersAndWait(DISC_SERVER_QUIT, 3000);

    // Anyone who didn't acknowledge in time gets dropped.
    for (size_t i = 0; i < g_netHost->peerCount; ++i)
        if (g_netHost->peers[i].state != ENET_PEER_STATE_DISCONNECTED)
            enet_peer_reset(&g_netHost->peers[i]);

    for (int ALL_NODES(p))
        g_netNodes[p].peer = NULL;

    g_netGotInitialSettings = false;
}

static void Net_ClientShutdown()
{
    if (g_netMode != NET_CLIENT || !g_netHost || !g_serverPeer)
        return;

    Net_DisconnectPeersAndWait(DISC_CLIENT_QUIT, 3000);

    if (g_serverPeer->state != ENET_PEER_STATE_DISCONNECTED)
        enet_peer_reset(g_serverPeer);

    g_serverPeer = NULL;
}

void Net_Deinitialize()
{
    if (g_netMode == NET_OFFLINE)
        return;

    if (g_netMode == NET_SERVER)
        Net_ServerShutdown();
    else if (g_netMode == NET_CLIENT)
        Net_ClientShutdown();

    enet_host_destroy(g_netHost);
    enet_deinitialize();

    g_netHost = NULL;
    g_netMode = NET_OFFLINE;
}

void Net_ResetToSinglePlayer()
{
    numplayers = ud.multimode = playerswhenstarted = g_maxPlayers = 1;
    myconnectindex = screenpeek = connecthead = 0;
    g_netGotInitialSettings                   = 0;
    g_netMode                                 = NET_OFFLINE;

    const bool wasInLevel = (ud.gm & MODE_GAME) != 0;   // must be read before G_BackToMenu overwrites ud.gm
    G_BackToMenu();
    if (wasInLevel)
    {
        ud.gm      = MODE_DEMO;   // same as "Quit to Title"
        ready2send = 0;           // otherwise G_PlaybackDemo returns immediately
    }
}

void Net_Disconnect(bool showScores)
{
    Net_DisconnectPeersAndWait(g_netMode == NET_SERVER ? DISC_SERVER_QUIT : DISC_CLIENT_QUIT, 1000);

    // Destroy the host as well. Net_Initialize refuses to start while g_netHost is set, so leaving it would block the next network game.
    if (g_netHost != NULL)
    {
        enet_host_destroy(g_netHost);
        g_netHost = NULL;
    }
    g_serverPeer = NULL;
    memset(g_netNodes, 0, sizeof(g_netNodes));

    enet_deinitialize();

    g_netMode = NET_OFFLINE;

    if (!quickExit && showScores)
    {
        if (playerswhenstarted > 1 && ud.gm & MODE_GAME && GTFLAGS(GAMETYPE_SCORESHEET))
        {
            G_BonusScreen(1);
            videoSetGameMode(ud.config.ScreenMode, ud.config.ScreenWidth, ud.config.ScreenHeight, ud.config.ScreenBPP, ud.detail);
        }
    }

    Net_ResetToSinglePlayer();
}


static void Net_AddPlayerOptionsToPacket(uint8_t *&pPacket, int playerNum)
{
    *pPacket++ = g_player[playerNum].ps->auto_aim;
    *pPacket++ = g_player[playerNum].ps->weaponswitch;
    *pPacket++ = g_player[playerNum].ps->palookup = g_player[playerNum].pcolor;
    *pPacket++                                    = g_player[playerNum].pteam;
    *pPacket++                                    = g_player[playerNum].isBot;
}

static void Net_GetPlayerOptionsFromPacket(uint8_t *&pPacket, int playerNum)
{
    g_player[playerNum].ps->auto_aim     = *pPacket++;
    g_player[playerNum].ps->weaponswitch = *pPacket++;
    g_player[playerNum].ps->palookup = g_player[playerNum].pcolor = playerColor_getValidPal(*pPacket++);
    g_player[playerNum].pteam                                     = *pPacket++;
    g_player[playerNum].isBot                                     = *pPacket++;
}

// Copies the weapon order from the config string (ud.wchoice) straight into the player.
//
// The wchoice command only queues a tick-aligned change, and that queue is dropped when the tick FIFO is cleared at level start. So an
// order that was set before a level (loaded from the settings file, or changed at the title screen) never reaches g_player[].wchoice
// by itself. This writes it directly, which is only safe while nothing is simulating: at join time, or at level start when offline.
// Same parsing and padding as the wchoice command: digits only, up to 10, with the rest padded. An empty string changes nothing.
void Net_ApplyConfigWeaponChoice(int playerNum)
{
    int         j = 0;
    const char *c = ud.wchoice;

    while ((*c >= '0') && (*c <= '9') && j < 10 && j < MAX_WEAPONS)
        g_player[playerNum].wchoice[j++] = *c++ - '0';

    if (j > 0)
        for (; j < 10 && j < MAX_WEAPONS; j++)
            g_player[playerNum].wchoice[j] = (j == 9) ? 1 : 2;
}

// Copies the local config into the player structure, so what we send is what this machine actually simulates with.
// Must be called before building any packet containing our own options, since ps values are otherwise only set later in app_main.
static void Net_RefreshLocalPlayerOptions(int playerNum)
{
    Net_ApplyConfigWeaponChoice(playerNum);

    auto &p = g_player[playerNum];
    p.ps->auto_aim     = ud.config.AutoAim;
    p.ps->weaponswitch = ud.weaponswitch;
    p.ps->palookup = p.pcolor = playerColor_getValidPal(ud.color);
    // Join-time only (before any simulation runs). Mid-match changes go through Net_QueuePlayerOptions / Net_ApplyPlayerSettings.
    // ps->team is deliberately left alone here; it's set from pteam when the player spawns.
    p.pteam = ud.team;
}

static void Net_AddWeaponChoiceToPacket(uint8_t *&pPacket, int playerNum)
{
    for (int i = 0; i < MAX_WEAPONS; i++)
        *pPacket++ = (uint8_t)g_player[playerNum].wchoice[i];
}

static void Net_GetWeaponChoiceFromPacket(uint8_t *&pPacket, int playerNum)
{
    for (int i = 0; i < MAX_WEAPONS; i++)
        g_player[playerNum].wchoice[i] = *pPacket++;
}

static void Net_AddPlayerNameToPacket(uint8_t *pPacketBase, uint8_t *&pCurrentPos, int playerNum)
{
    ptrdiff_t bytesUsed       = pCurrentPos - pPacketBase;
    ptrdiff_t packetRemaining = PACKBUFSIZ - bytesUsed;

    // Is there even room for a single character and a null terminator?
    if (packetRemaining <= 1)
        return;

    // We can only write up to the player name size OR the remaining packet size, whichever is smaller
    size_t maxWrite = (sizeof(g_player[0].user_name) < (size_t)packetRemaining) ? sizeof(g_player[0].user_name) : (size_t)packetRemaining;

    int result = Bsnprintf((char *)pCurrentPos, maxWrite, "%s", g_player[playerNum].user_name);

    // Clamp to physical bytes written if truncation occurred
    size_t actualBytesWritten = (result >= (int)maxWrite) ? (maxWrite - 1) : (size_t)result;

    // Advance past the written string data + the null terminator
    pCurrentPos += actualBytesWritten + 1;
}

// packetLength is the number of valid bytes in the received packet (from ENet's dataLength, minus any trailer the caller doesn't want read).
// It must NOT be PACKBUFSIZ: received packets are only as big as the sender made them.
static void Net_GetPlayerNameFromPacket(uint8_t *pPacketBase, int32_t packetLength, uint8_t *&pCurrentPos, int playerNum)
{
    // Calculate exactly how far we are into the packet
    ptrdiff_t bytesUsed       = pCurrentPos - pPacketBase;
    ptrdiff_t packetRemaining = (ptrdiff_t)packetLength - bytesUsed;

    // Have we already exceeded the packet boundaries?
    if (packetRemaining <= 0)
        return;

    // Find the end of the string without ever looking past the packet, even if the terminator is missing.
    size_t len = 0;
    while ((ptrdiff_t)len < packetRemaining && pCurrentPos[len] != 0)
        len++;

    size_t maxTargetStorage = sizeof(g_player[0].user_name);
    size_t copyLen          = (len < maxTargetStorage - 1) ? len : (maxTargetStorage - 1);

    Bmemcpy(g_player[playerNum].user_name, pCurrentPos, copyLen);
    g_player[playerNum].user_name[copyLen] = 0;

    // Advance past the whole string on the wire (even if we truncated it) + the null terminator, but never past the end of the packet.
    pCurrentPos += len;
    if ((ptrdiff_t)len < packetRemaining)
        pCurrentPos++;
}

// Writes boardfilename as a null terminated string. Never writes past the end of packbuf.
// Reserves 1 byte at the end, since sendPacketToAll appends the node byte to NETCHAN_CLIENTDATA packets.
static void Net_AddBoardFileNameToPacket(uint8_t *pPacketBase, uint8_t *&pCurrentPos)
{
    ptrdiff_t bytesUsed       = pCurrentPos - pPacketBase;
    ptrdiff_t packetRemaining = (PACKBUFSIZ - 1) - bytesUsed;

    // Not even room for the null terminator.
    if (packetRemaining < 1)
        return;

    // We can only write up to the board filename size OR the remaining packet size, whichever is smaller
    size_t maxWrite = (sizeof(boardfilename) < (size_t)packetRemaining) ? sizeof(boardfilename) : (size_t)packetRemaining;

    // Always null terminates, even on truncation (maxWrite >= 1).
    int result = Bsnprintf((char *)pCurrentPos, maxWrite, "%s", boardfilename);

    // Clamp to physical bytes written if truncation occurred
    size_t actualBytesWritten = (result >= (int)maxWrite) ? (maxWrite - 1) : (size_t)result;

    // Advance past the written string data + the null terminator
    pCurrentPos += actualBytesWritten + 1;
}

// Reads a null terminated string from the packet into pDest, without ever reading past packetLength bytes from pPacketStart.
// A string with no terminator inside the packet is truncated at the packet end.
// packetLength is the number of valid bytes in the received packet (see Net_GetPlayerNameFromPacket).
static void Net_GetBoardFileNameFromPacket(uint8_t *pPacketBase, int32_t packetLength, uint8_t *&pCurrentPos, char *pDest, size_t destSize)
{
    pDest[0] = 0;

    ptrdiff_t bytesUsed       = pCurrentPos - pPacketBase;
    ptrdiff_t packetRemaining = (ptrdiff_t)packetLength - bytesUsed;

    // Have we already exceeded the packet boundaries?
    if (packetRemaining <= 0)
        return;

    size_t len = 0;
    while ((ptrdiff_t)len < packetRemaining && pCurrentPos[len] != 0)
        len++;

    size_t copyLen = (len < destSize - 1) ? len : (destSize - 1);
    Bmemcpy(pDest, pCurrentPos, copyLen);
    pDest[copyLen] = 0;

    // Skip the whole string on the wire (even if we truncated it) plus the terminator, but never past the end.
    pCurrentPos += len;
    if ((ptrdiff_t)len < packetRemaining)
        pCurrentPos++;
}

void Net_SendInitialSettings(int nodeIndex)
{
    uint8_t *pPacket = packbuf;
    *pPacket++       = PACKET_TYPE_INIT_SETTINGS;
    *pPacket++       = numplayers;
    *pPacket++       = ud.multimode;
    *pPacket++       = ud.m_level_number;
    *pPacket++       = ud.m_volume_number;
    *pPacket++       = ud.m_player_skill;
    *pPacket++       = ud.m_coop;
    *pPacket++       = ud.warp_on;
    *pPacket++       = ud.fraglimit;
    *pPacket++       = ud.timelimit;
    *pPacket++       = ud.playerai;
    B_BUF32(pPacket, ud.m_dmflags);
    pPacket += sizeof(int32_t);
    B_BUF32(pPacket, botNameSeed);
    pPacket += sizeof(int32_t);

    for (int i = 0; i < ud.multimode; i++)
    {
        G_MaybeAllocPlayer(i);
        Net_AddPlayerOptionsToPacket(pPacket, i);
        Net_AddWeaponChoiceToPacket(pPacket, i);
        Net_AddPlayerNameToPacket(packbuf, pPacket, i);
        *pPacket++ = g_player[i].connected;
    }

    *pPacket++ = nodeIndex;  // Tell the client which node they are assigned to. This will be important later when we implement multiple players per node.
    LOG_F(INFO, "Client Node: %d, player id: %d", nodeIndex, g_netNodes[nodeIndex].playerIdx);

    uint8_t *numNodes = pPacket++;  // Keep position so we can increment it later.
    *numNodes         = 0; 
    for (int ALL_NODES(node))
    {
        if (g_netNodes[node].peer == NULL)
            continue;

        (*numNodes)++;
        *pPacket++ = node;
        *pPacket++ = g_netNodes[node].playerIdx;
    }

    LOG_F(INFO, "Nodes on server: %d", *numNodes);

    // The host's user map (-map, or picked from the menu), so clients don't each need the same -map on their command line.
    // Last in the packet on purpose: if there's no room for it, clients just don't get a map and everything before it is still intact.
    Net_AddBoardFileNameToPacket(packbuf, pPacket);

    sendPacketToClient(nodeIndex, NETCHAN_CONNECTINFO, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);
}

void Net_GetInitialSettings(uint8_t *pPacketBase, int32_t packetLength, uint8_t *pPacket)
{
    numplayers         = *pPacket++;
    ud.multimode       = *pPacket++;
    ud.m_level_number  = *pPacket++;
    ud.m_volume_number = *pPacket++;
    ud.m_player_skill  = *pPacket++;
    ud.m_coop          = *pPacket++;
    ud.warp_on         = *pPacket++;
    ud.fraglimit       = *pPacket++;
    ud.timelimit       = *pPacket++;
    ud.playerai        = *pPacket++;
    ud.m_dmflags       = (int32_t)B_UNBUF32(pPacket);
    pPacket += sizeof(int32_t);
    botNameSeed = (int32_t)B_UNBUF32(pPacket);
    pPacket += sizeof(int32_t);

    LOG_F(INFO, "Number of players: %d, multimode: %d", numplayers, ud.multimode);

    for (int i = 0; i < ud.multimode; i++)
    {
        G_MaybeAllocPlayer(i);
        Net_GetPlayerOptionsFromPacket(pPacket, i);
        Net_GetWeaponChoiceFromPacket(pPacket, i);
        Net_GetPlayerNameFromPacket(pPacketBase, packetLength, pPacket, i);
        g_player[i].connected = *pPacket++;
    }

    g_myNetNodeIdx                       = *pPacket++;
    int32_t numNodes = *pPacket++;
    LOG_F(INFO, "My Node: %d, Nodes on server: %d", g_myNetNodeIdx, numNodes);
    for (int i = 0; i < numNodes; i++)
    {
        int node = *pPacket++;
        g_netNodes[node].playerIdx = *pPacket++;

        if (node == g_myNetNodeIdx)
        {
            myconnectindex = g_netNodes[node].playerIdx;
            LOG_F(INFO, "My player index: %d", myconnectindex);
        }

    }

    // The host decides the user map. Whatever we had (e.g. our own -map) is replaced, even if the host has none.
    // From here on it's treated the same as if -map had been passed on our command line. See the CommandMap handling in app_main.
    char mapName[sizeof(boardfilename)];
    Net_GetBoardFileNameFromPacket(pPacketBase, packetLength, pPacket, mapName, sizeof(mapName));
    Bstrcpy(boardfilename, mapName);

    if (boardfilename[0] != 0)
    {
        bool haveMap = false;

        if (VOLUMEONE)
        {
            LOG_F(ERROR, "The host is using a user map, which is available in the registered version only!");
        }
        else
        {
            Bcorrectfilename(boardfilename, 0);

            int fil = kopen4loadfrommod(boardfilename, 0);
            if (fil != -1)
            {
                LOG_F(INFO, "Using level: '%s'.", boardfilename);
                kclose(fil);
                haveMap = true;
            }
            else
            {
                LOG_F(ERROR, "Level '%s' not found.", boardfilename);
            }
        }

        if (haveMap)
        {
            ud.m_level_number  = 7;
            ud.m_volume_number = 0;
        }
        else
        {
            boardfilename[0] = 0;

            // Don't end up on E1L8 because the host was on a user map we can't load.
            if (ud.m_level_number == 7 && ud.m_volume_number == 0)
                ud.m_level_number = 0;
        }
    }

    if (M_DMFLAGS_TEST(DMFLAG_ALLOWVISIBILITYCHANGE))
        LOG_F(INFO, "Visibility adjustment enabled for multiplayer.");
    if (M_DMFLAGS_TEST(DMFLAG_DISABLEUNLAGGED))
        LOG_F(INFO, "Unlagged disabled.");

    g_netGotInitialSettings = true;
}

static void Net_SendClientInfo()
{
    if (!g_serverPeer || g_netMode != NET_CLIENT)
        return;

    uint8_t *pPacket = packbuf;

    *pPacket++ = PACKET_TYPE_CLIENT_INFO;
    *pPacket++ = (char)BYTEVERSION;
    *pPacket++ = (char)atoi(s_buildRev);

    // Until the server answers, our own player is index 0 locally.
    Net_RefreshLocalPlayerOptions(0);
    Net_AddPlayerOptionsToPacket(pPacket, 0);
    Net_AddWeaponChoiceToPacket(pPacket, 0);
    Net_AddPlayerNameToPacket(packbuf, pPacket, 0);

    sendPacketToServer(NETCHAN_CONNECTINFO, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);
}

static void Net_GetClientInfo(uint8_t *packetBase, int32_t packetLength, uint8_t *pPacket, int nodeIndex)
{
    if (!g_netNodes[nodeIndex].peer || g_netMode != NET_SERVER)
        return;

    // PACKET_TYPE_CLIENT_INFO
    //
    // Get version information
    char clientByteVer  = *pPacket++;
    char clientRevision = *pPacket++;

    int localPlayers = 1;  // For now, we only support one local player per client. This may change in the future.

    {
        int32_t playerNum = findFreePlayerNum();
        if (playerNum == -1)
        {
            LOG_F(ERROR, "Couldn't find free slot for client!");
            enet_peer_disconnect_now(g_netNodes[nodeIndex].peer, DISC_SERVER_FULL);
            return;
        }

        LOG_F(INFO, "Server: Assigning player index %d to node %d", playerNum, nodeIndex);
        g_netNodes[nodeIndex].playerIdx = playerNum;

        G_MaybeAllocPlayer(playerNum);
        Net_GetPlayerOptionsFromPacket(pPacket, playerNum);
        Net_GetWeaponChoiceFromPacket(pPacket, playerNum);
        Net_GetPlayerNameFromPacket(packetBase, packetLength, pPacket, playerNum);
        g_player[playerNum].connected = true;
        g_player[playerNum].isBot     = false;
        g_player[playerNum].ps->team  = g_player[playerNum].pteam;
    }

    // End packet read.

    int32_t firstPlayer    = g_netNodes[nodeIndex].playerIdx;
    char    serverRevision = (char)atoi(s_buildRev);
    if (clientRevision != serverRevision)
    {
        LOG_F(WARNING, "%s: Client revision mismatch! Got %d, expected %d.", g_player[firstPlayer].user_name, clientRevision, serverRevision);
        enet_peer_disconnect_now(g_netNodes[nodeIndex].peer, DISC_VERSION_MISMATCH);
        return;
    }
    else if (clientByteVer != BYTEVERSION)
    {
        LOG_F(WARNING, "%s: Game version mismatch! Got %d, expected %d.", g_player[firstPlayer].user_name, clientByteVer, BYTEVERSION);
        enet_peer_disconnect_now(g_netNodes[nodeIndex].peer, DISC_VERSION_MISMATCH);
        return;
    }
    else if ((numplayers + localPlayers) > g_maxPlayers)
    {
        LOG_F(WARNING, "%s: Client tried to connect with too many local players! Maximum is %d", g_player[firstPlayer].user_name, g_maxPlayers);
        enet_peer_disconnect_now(g_netNodes[nodeIndex].peer, DISC_SERVER_FULL);
        return;
    }

    Bsnprintf(tempbuf, sizeof(tempbuf), "%s connected! (x%d)", g_player[firstPlayer].user_name, 1);
    if (!g_netDedicated)
        G_AddUserQuote(tempbuf);
    else
        LOG_F(INFO, tempbuf);

    numplayers += localPlayers;
    if (numplayers > ud.multimode)  // If we have more players than bots
        ud.multimode = numplayers;

    g_netNodes[nodeIndex].gotInfo = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tick-aligned player settings.
//
// Anything the simulation reads (weaponswitch, auto_aim, weapon order, team) must change on the same tick on every peer.
// Instead of sending these as standalone packets, a settings change is queued here, attached to our next input tick,
// and travels with that input through the server to every client. The simulation applies it when it consumes that tick.
// ---------------------------------------------------------------------------------------------------------------------
static bool    s_settingsQueued = false;                     // A change is waiting to be attached to the next input tick.
static bool    s_wchoiceKnown   = false;                      // s_wchoice holds the latest weapon order we asked for.
static uint8_t s_wchoice[MAX_WEAPONS];

void Net_ResetLocalSettings(void)
{
    s_settingsQueued = false;
    s_wchoiceKnown   = false;
}

// Queue our current menu/config options (auto-aim, weapon switch, color, team). Values are sampled when the change is attached.
// newWchoice is a new, fully padded weapon order, or NULL to leave the weapon order as it is.
void Net_QueuePlayerOptions(const int32_t *newWchoice)
{
    if (newWchoice != NULL)
    {
        for (int i = 0; i < MAX_WEAPONS; i++)
            s_wchoice[i] = (uint8_t)newWchoice[i];

        s_wchoiceKnown = true;
    }

    s_settingsQueued = true;
}

// If a settings change is queued, attach it to this tick's data for our own player and flag the input with EXTBIT_SETTINGS.
// Must be called after the tick's input has been written, since that overwrites extbits.
static void Net_AttachQueuedSettingsToTick(tickData_t *tick, int playerNum)
{
    if (!s_settingsQueued)
        return;

    s_settingsQueued = false;

    // Until the first weapon order change, the applied order is the latest one.
    if (!s_wchoiceKnown)
    {
        for (int i = 0; i < MAX_WEAPONS; i++)
            s_wchoice[i] = (uint8_t)g_player[playerNum].wchoice[i];
        s_wchoiceKnown = true;
    }

    playerSettings_t &s = tick->settings[playerNum];
    s.autoAim           = ud.config.AutoAim;
    s.weaponSwitch      = ud.weaponswitch;
    s.color             = playerColor_getValidPal(ud.color);
    s.team              = ud.team;
    for (int i = 0; i < MAX_WEAPONS; i++)
        s.wchoice[i] = s_wchoice[i];

    tick->playerInput[playerNum].extbits |= EXTBIT_SETTINGS;
}

// Called from the simulation (G_MoveLoop) on the tick the settings were attached to. Must be fully deterministic.
void Net_ApplyPlayerSettings(int playerNum, const playerSettings_t &s)
{
    auto &p = g_player[playerNum];

    p.ps->auto_aim     = s.autoAim;
    p.ps->weaponswitch = s.weaponSwitch;
    p.ps->palookup = p.pcolor = playerColor_getValidPal(s.color);

    for (int i = 0; i < MAX_WEAPONS; i++)
        p.wchoice[i] = s.wchoice[i];

    p.pteam = s.team;
    if (s.team != p.ps->team && s.team < MAXPLAYERS)
    {
        p.ps->team = s.team;
        if (Gametypes[ud.coop].flags & GAMETYPE_TDM)
        {
            actor[p.ps->i].htpicnum = APLAYERTOP;
            P_QuickKill(p.ps);
        }
    }
}

static void Net_AddSettingsToPacket(int *j, const playerSettings_t &s)
{
    packbuf[(*j)++] = s.autoAim;
    packbuf[(*j)++] = s.weaponSwitch;
    packbuf[(*j)++] = s.color;
    packbuf[(*j)++] = s.team;
    for (int i = 0; i < MAX_WEAPONS; i++)
        packbuf[(*j)++] = s.wchoice[i];
}

static void Net_GetSettingsFromPacket(uint8_t *pPacket, int *j, playerSettings_t &s)
{
    s.autoAim      = pPacket[(*j)++];
    s.weaponSwitch = pPacket[(*j)++];
    s.color        = pPacket[(*j)++];
    s.team         = pPacket[(*j)++];
    for (int i = 0; i < MAX_WEAPONS; i++)
        s.wchoice[i] = pPacket[(*j)++];
}

void Net_SendUserMapName(void)
{
    // Anyone can set the user map (the host from the menu, clients when calling a vote). The server relays it to everyone else.
    // An empty name means "no user map" and is also how a peer reports that it doesn't have the map.
    if (g_netMode == NET_OFFLINE)
        return;

    Bcorrectfilename(boardfilename, 0);

    uint8_t *pPacket = packbuf;
    *pPacket++       = PACKET_TYPE_USER_MAP;

    Net_AddBoardFileNameToPacket(packbuf, pPacket);

    sendPacketClientOrServer(NETCHAN_CLIENTDATA, packbuf, (int)(pPacket - packbuf), ENET_PACKET_FLAG_RELIABLE);
}

// Returns true if the server shouldn't relay this packet.
static bool Net_GetUserMap(uint8_t *pPacketBase, int32_t packetLength, uint8_t *&pPacket)
{
    char name[sizeof(boardfilename)];
    Net_GetBoardFileNameFromPacket(pPacketBase, packetLength, pPacket, name, sizeof(name));

    Bstrcpy(boardfilename, name);
    Bcorrectfilename(boardfilename, 0);

    bool cleared = false;

    if (boardfilename[0] != 0)
    {
        int fil;
        if ((fil = kopen4loadfrommod(boardfilename, 0)) < 0)
        {
            // We don't have this map. Clear it, and tell everyone it's unavailable.
            Bmemset(boardfilename, 0, sizeof(boardfilename));
            Net_SendUserMapName();
            cleared = true;
        }
        else
            kclose(fil);
    }

    if (ud.m_level_number == 7 && ud.m_volume_number == 0 && boardfilename[0] == 0)
        ud.m_level_number = 0;

    // If the server cleared it, it already told everyone (including the sender). Relaying the original would undo that.
    return cleared && g_netMode == NET_SERVER;
}

static void Net_AddPlayerPingToPacket(uint8_t *&pPacket, int playerNum)
{
    B_BUF32(pPacket, g_player[playerNum].ping);
    pPacket += sizeof(int32_t);
}

static void Net_GetPlayerPingFromPacket(uint8_t *&pPacket, int playerNum)
{
    g_player[playerNum].ping = (uint32_t)B_UNBUF32(pPacket);
    pPacket += sizeof(int32_t);
}

static void Net_SendPing(void)
{
    if (g_netMode != NET_SERVER)
        return;

    static uint32_t lastPingTime;

    uint32_t tics = timerGetTicks();

    uint8_t *pPacket = packbuf;
    if (tics - lastPingTime >= 1000)
    {
        *pPacket++ = PACKET_TYPE_PING;
        lastPingTime = tics;

        for (int ALL_CLIENTS(i))
            Net_AddPlayerPingToPacket(pPacket, i);

        sendPacketToAll(NETCHAN_SERVERDATA, packbuf, (int)(pPacket - packbuf), ENET_PACKET_FLAG_RELIABLE);
    }
}

void Net_GetPing(uint8_t *pPacket)
{
    for (int ALL_CLIENTS(i))
        Net_GetPlayerPingFromPacket(pPacket, i);
}

void Net_SendRTS(int ridiculeNum)
{
    uint8_t *pPacket = packbuf;
    *pPacket++ = PACKET_TYPE_RTS;
    *pPacket++ = ridiculeNum;

    sendPacketClientOrServer(NETCHAN_CLIENTDATA, packbuf, (int)(pPacket - packbuf), ENET_PACKET_FLAG_RELIABLE);
}

void Net_GetRTS(uint8_t *pPacket)
{
    if (rts_numlumps == 0)
        return;

    if (ud.config.SoundToggle == 0 || ud.lockout == 1 || ud.config.FXDevice < 0 || !(ud.config.VoiceToggle & 4))
        return;

    int ridiculeNum = (*pPacket++);

    rtsptr = (char *)RTS_GetSound(ridiculeNum - 1);
    FX_Play3D(rtsptr, RTS_SoundLength(ridiculeNum - 1), FX_ONESHOT, 0, 0, 1, 255, fix16_one, -ridiculeNum);
    g_RTSPlaying = 7;
}

void Net_SendRTSText(int ridiculeNum)
{
    // Packet layout matches Net_EnterMessage: [0] type, [1] target (255 = everyone), [2...] text (not null terminated).
    uint8_t *pPacket = packbuf;

    *pPacket++ = PACKET_TYPE_MESSAGE;
    *pPacket++ = 255;

    size_t textLen = Bstrlen(ud.ridecule[ridiculeNum - 1]);
    if (textLen > PACKBUFSIZ - 2)
        textLen = PACKBUFSIZ - 2;

    Bmemcpy(pPacket, ud.ridecule[ridiculeNum - 1], textLen);

    int packetLength = (int)((pPacket - packbuf) + textLen);

    sendPacketClientOrServer(NETCHAN_CHAT, packbuf, packetLength, ENET_PACKET_FLAG_RELIABLE);
}

void Net_Initialize()
{
    if (g_netMode == NET_OFFLINE || g_netHost != NULL)
        return;

    Net_ClearFIFO();
    memset(g_netNodes, 0, sizeof(g_netNodes));
    g_netHostLeft = false;

    //if (!g_netDedicated)
    //{
    //    g_netNodes[0].numPlayers = g_numLocalPlayers;
    //    for (int i = 0; i < g_numLocalPlayers; i++) g_netNodes[0].playerIds[i] = i;
    //}

    if (enet_initialize() != 0)
    {
        LOG_F(ERROR, "An error occurred while initializing ENet.");
        return;
    }

    LOG_F(INFO, "Gathering players...");

    if (g_netMode == NET_SERVER)
    {
        ENetEvent event;
        numplayers = 1;

        g_netENetAddress.host = ENET_HOST_ANY;
        g_netENetAddress.port = g_netPort;
        g_netHost             = enet_host_create(&g_netENetAddress, MAXPLAYERS, NETCHAN_MAX, 0, 0);
        if (!g_netHost)
        {
            LOG_F(ERROR, "An error occurred while trying to create an ENet server host.");
            Net_Deinitialize();
            return;
        }

        // Skip this segment if we're in Client/Server Asynchronous. (Not yet implemented)
        {
            while (numplayers < g_maxPlayers)
            {
                handleevents();
                if (quitevent)
                {
                    Net_Deinitialize();
                    G_Shutdown();
                }
                if (!g_netDedicated && KB_KeyPressed(sc_Escape))
                {
                    Net_Deinitialize();
                    Net_ResetToSinglePlayer();
                    return;
                }

                // Wait for clients
                if (!g_netDedicated)
                {
                    sprintf(tempbuf, "Waiting for players (%i\\%i)", numplayers, g_maxPlayers);
                    G_DrawScreenWithText(LOADSCREEN, "Network Game", NULL, tempbuf);
                    G_PrintGameQuotes();
                    videoNextPage();
                }

                enet_host_service(g_netHost, NULL, 0);
                if (enet_host_check_events(g_netHost, &event) > 0)
                {
                    switch (event.type)
                    {
                        case ENET_EVENT_TYPE_CONNECT:
                            {
                                char ipaddr[32];

                                enet_address_get_host_ip(&event.peer->address, ipaddr, sizeof(ipaddr));
                                LOG_F(INFO, "Client connected: %s:%u", ipaddr, event.peer->address.port);
                                event.peer->data = (void *)(intptr_t)-1;

                                if(event.data != BYTEVERSION)
                                    enet_peer_disconnect_now(event.peer, DISC_VERSION_MISMATCH);

                                // NOTE: Maybe move peer out of g_netNodes, find free node via seeking through peer data.
                                //       This might be a good idea anyway, since peer is irrelevant to clients.
                                //       Haven't decided yet which would be easier...
                                // Find a free node slot.
                                int nodeIdx = findFreeNode();
                                if (nodeIdx != -1)
                                {
                                    event.peer->data               = (void *)(intptr_t)nodeIdx;
                                    g_netNodes[nodeIdx].peer       = event.peer;
                                    g_netNodes[nodeIdx].gotInfo    = false;
                                }
                                else
                                {
                                    enet_peer_disconnect_now(event.peer, DISC_SERVER_FULL);
                                    LOG_F(WARNING, "Server is full, disconnecting client: %s:%u", ipaddr, event.peer->address.port);
                                }
                                break;
                            }
                        case ENET_EVENT_TYPE_DISCONNECT:
                            {
                                char ipaddr[32];
                                enet_address_get_host_ip(&event.peer->address, ipaddr, sizeof(ipaddr));
                                LOG_F(INFO, "Client disconnected: %s:%u", ipaddr, event.peer->address.port);

                                int32_t const node = getNodeIndexFromPeer(event.peer);
                                if (node != -1)
                                    Net_CloseNode(node);

                                break;
                            }
                        case ENET_EVENT_TYPE_RECEIVE:
                            {
                                if (event.channelID == NETCHAN_CONNECTINFO)
                                {
                                    const int32_t node    = getNodeIndexFromPeer(event.peer);
                                    uint8_t      *pPacket = event.packet->data;
                                    switch (*pPacket++)
                                    {
                                        case PACKET_TYPE_CLIENT_INFO:
                                            {
                                                Net_GetClientInfo(event.packet->data, (int32_t)event.packet->dataLength, pPacket, node);
                                                break;
                                            }
                                    }
                                }
                                enet_packet_destroy(event.packet);
                                break;
                            }
                        default: break;
                    }
                }
            }

            LOG_F(INFO, "All clients connected");

            //DukeBot_InitializeAll();

            // Send player id and connection information
            myconnectindex = 0;
            Net_RefreshLocalPlayerOptions(myconnectindex);
            for (int ALL_NODES(nodeIdx))
                if (g_netNodes[nodeIdx].peer != NULL)
                    Net_SendInitialSettings(nodeIdx);

            enet_host_service(g_netHost, NULL, 0);
        }
    }
    else if (g_netMode == NET_CLIENT)
    {
        ENetEvent event;
        sprintf(tempbuf, "Connecting to %s:%u", g_netAddress, g_netPort);
        LOG_F(INFO, "%s", tempbuf);
        if (!g_netDedicated)
        {
            G_DrawScreenWithText(LOADSCREEN, "Network Game", NULL, tempbuf);
            videoNextPage();
        }
        g_netHost = enet_host_create(NULL, 1, NETCHAN_MAX, 0, 0);
        if (g_netHost == NULL)
        {
            LOG_F(ERROR, "Couldn't create an ENet host for the connection.");
            enet_deinitialize();
            Net_ResetToSinglePlayer();
            return;
        }

        if (enet_address_set_host(&g_netENetAddress, g_netAddress) != 0)
        {
            LOG_F(ERROR, "Couldn't resolve host '%s'.", g_netAddress);
            Net_Deinitialize();
            Net_ResetToSinglePlayer();
            return;
        }
        g_netENetAddress.port = g_netPort;

        // The host might still be starting up, so keep trying for a while instead of giving up after one attempt.
        // ENet retransmits the connect request itself, but with exponential backoff, so a host that comes up late in a long
        // wait can still be missed. A fresh attempt every couple of seconds catches it much sooner.
        // Don't make this short. Abandoning an attempt whose handshake is merely slow (long distance, packet loss) is harmful:
        // the host may have completed it, and a late reply to the abandoned attempt can then be mistaken for the reply to the
        // next one. ENet ends a truly dead attempt on its own with a DISCONNECT event, so this is only a backstop.
        const uint32_t connectAttemptMs = 8000;   // How long each attempt gets.
        const uint32_t connectTotalMs   = 20000;  // How long we keep trying overall.
        const uint32_t connectStart     = timerGetTicks();

        bool connected = false;
        bool cancelled = false;

        for (int attempt = 1; !connected && !cancelled && (uint32_t)(timerGetTicks() - connectStart) < connectTotalMs; attempt++)
        {
            if (!g_netDedicated)
            {
                Bsprintf(tempbuf, "Connecting to %s:%u (attempt %d, ESC to cancel)", g_netAddress, g_netPort, attempt);
                G_DrawScreenWithText(LOADSCREEN, "Network Game", NULL, tempbuf);
                videoNextPage();
            }

            g_serverPeer = enet_host_connect(g_netHost, &g_netENetAddress, NETCHAN_MAX, BYTEVERSION);

            if (!g_serverPeer)
            {
                LOG_F(INFO, "No available peers for initiating an ENet connection.");
                Net_Deinitialize();
                Net_ResetToSinglePlayer();
                return;
            }

            const uint32_t attemptStart = timerGetTicks();

            // Service in short slices so the window stays responsive and the attempt can be cancelled.
            while (!connected && !cancelled && (uint32_t)(timerGetTicks() - attemptStart) < connectAttemptMs)
            {
                handleevents();
                if (quitevent)
                {
                    Net_ClientShutdown();
                    G_Shutdown();
                }
                if (!g_netDedicated && KB_KeyPressed(sc_Escape))
                {
                    cancelled = true;
                    break;
                }

                const int result = enet_host_service(g_netHost, &event, 100);
                if (result < 0)
                    break;  // Socket error. This attempt is dead.

                if (result > 0)
                {
                    if (event.type == ENET_EVENT_TYPE_CONNECT)
                        connected = true;
                    else if (event.type == ENET_EVENT_TYPE_DISCONNECT || event.type == ENET_EVENT_TYPE_DISCONNECT_TIMEOUT)
                        break;  // Refused or timed out. This attempt is dead.
                    else if (event.type == ENET_EVENT_TYPE_RECEIVE)
                        enet_packet_destroy(event.packet);
                }
            }

            // Throw a failed attempt away so the next one starts clean (we only have the one peer slot).
            // Tell the server too (best effort), otherwise a handshake it already completed lingers there as a ghost peer
            // that holds a node until it times out.
            if (!connected && g_serverPeer->state != ENET_PEER_STATE_DISCONNECTED)
            {
                enet_peer_disconnect_now(g_serverPeer, DISC_CLIENT_QUIT);
                if (g_serverPeer->state != ENET_PEER_STATE_DISCONNECTED)
                    enet_peer_reset(g_serverPeer);
            }
        }

        if (cancelled)
        {
            LOG_F(INFO, "Connection to %s:%i cancelled.", g_netAddress, g_netPort);
            Net_Deinitialize();
            Net_ResetToSinglePlayer();
            return;
        }

        if (connected)
        {
            LOG_F(INFO, "Connected to %s:%i", g_netAddress, g_netPort);
            Net_SendClientInfo();  // Connection established, send our info to the server.
        }
        else
        {
            LOG_F(INFO, "Could not connect to %s:%i", g_netAddress, g_netPort);
            Net_Deinitialize();
            return;
        }

        bool bWaitServer = true;

        while (bWaitServer)
        {
            handleevents();
            if (quitevent)
            {
                Net_ClientShutdown();
                G_Shutdown();
            }
            if (!g_netDedicated && KB_KeyPressed(sc_Escape))
            {
                Net_Deinitialize();
                Net_ResetToSinglePlayer();
                return;
            }

            if (!g_netDedicated)
            {
                G_DrawScreenWithText(LOADSCREEN, "Network Game", NULL, "Connected. Waiting for init.");
                videoNextPage();
            }

            enet_host_service(g_netHost, NULL, 0);

            if (enet_host_check_events(g_netHost, &event) > 0)
            {
                switch (event.type)
                {
                    case ENET_EVENT_TYPE_CONNECT:
                        break;
                    case ENET_EVENT_TYPE_DISCONNECT:
                        // event.data comes from the other end, so don't index with it unchecked.
                        LOG_F(INFO, "Lost connection to server, reason: %s", event.data < (sizeof(g_disconnectReasons) / sizeof(g_disconnectReasons[0])) ? g_disconnectReasons[event.data] : "Unknown");
                        Net_Deinitialize();
                        Net_ResetToSinglePlayer();
                        bWaitServer = false;
                        return;
                    case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
                        // Connected, but the server went quiet before sending its settings. Without this the loop just spins on a dead peer forever.
                        LOG_F(INFO, "Lost connection to server: timed out waiting for its settings.");
                        Net_Deinitialize();
                        Net_ResetToSinglePlayer();
                        bWaitServer = false;
                        return;
                    case ENET_EVENT_TYPE_RECEIVE:
                        {
                            //initprintf("NETEVENT\n");
                            if (event.channelID == NETCHAN_CONNECTINFO)
                            {
                                uint8_t *pPacket = event.packet->data;
                                switch (*pPacket++)
                                {
                                    case PACKET_TYPE_INIT_SETTINGS:
                                        {
                                            Net_GetInitialSettings(event.packet->data, (int32_t)event.packet->dataLength, pPacket);
                                            bWaitServer = false;
                                            break;
                                        }
                                }
                            }
                            enet_packet_destroy(event.packet);
                            break;
                        }
                    default: break;
                }
            }
        }

        enet_host_service(g_netHost, NULL, 0);
        LOG_F(INFO, "Successfully connected to server");
    }
}

void Net_SendPlayerName(void)
{
    int l;

    for (l = 0; (unsigned)l < sizeof(szPlayerName) - 1; l++)
        g_player[myconnectindex].user_name[l] = Btoupper(szPlayerName[l]);
    g_player[myconnectindex].user_name[l] = 0;

    if (numplayers < 2)
        return;

    uint8_t *pPacket = packbuf;

    *pPacket++ = PACKET_TYPE_PLAYER_NAME;
    *pPacket++ = myconnectindex;

    Net_AddPlayerNameToPacket(packbuf, pPacket, myconnectindex);

    sendPacketToServer(NETCHAN_CLIENTDATA, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);
}

// Returns true if we blocked the name.
bool Net_GetPlayerName(int node, uint8_t *pPacketBase, int32_t packetLength, uint8_t *&pPacket)
{
    int playerNum = *pPacket++;

    if(playerNum != g_netNodes[node].playerIdx)
    {
        LOG_F(WARNING, "Player %d sent a name packet for player %d. Ignoring.", g_netNodes[node].playerIdx, playerNum);
        return true;
    }

    Net_GetPlayerNameFromPacket(pPacketBase, packetLength, pPacket, playerNum);

    LOG_F(INFO, "Player %d's name is now %s", playerNum, g_player[playerNum].user_name);

    return false;
}

void Net_InitiateVote()
{
    uint8_t *pPacket = packbuf;
    *pPacket++       = PACKET_TYPE_MAP_VOTE_INITIATE;
    *pPacket++ = vote.starter = myconnectindex;
    *pPacket++ = vote.episode = ud.m_volume_number;
    *pPacket++ = vote.level = ud.m_level_number;
    *pPacket++ = vote.skill = ud.m_player_skill;
    *pPacket++ = vote.gametype = ud.m_coop;
    B_BUF32(pPacket, ud.m_dmflags);
    pPacket += sizeof(int32_t);
    vote.dmflags = ud.m_dmflags;

    sendPacketToServer(NETCHAN_CLIENTDATA, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);

    for (int32_t ALL_PLAYERS(i))
        g_player[i].gotvote = 0;

    g_player[myconnectindex].gotvote = 1;

    vote.yes_votes = 1;
}

// Return true if we blocked the vote.
static bool Net_GetInitiateVote(int node, uint8_t *pPacket)
{
    int32_t       playerNum = *pPacket++;

    // To-Do: Make Net_CheckValidPlayerForNode.
    if (playerNum != g_netNodes[node].playerIdx)
    {
        OSD_Printf("%s: Player index doesn't match client node!\n", __func__);
        return true;  // Reject it.
    }

    vote.starter  = playerNum;
    vote.episode  = *pPacket++;
    vote.level    = *pPacket++;
    vote.skill    = *pPacket++;
    vote.gametype = *pPacket++;
    vote.dmflags  = (int32_t)B_UNBUF32(pPacket);
    pPacket += sizeof(int32_t);

    for (int32_t ALL_PLAYERS(i)) g_player[i].gotvote = 0;

    g_player[playerNum].gotvote = 1;

    vote.yes_votes = 1;

    Bsprintf(tempbuf, "%s^00 HAS CALLED A VOTE TO CHANGE MAP TO %s (E%dL%d)", g_player[playerNum].user_name, g_mapInfo[vote.episode * MAXLEVELS + vote.level].name,
             vote.episode + 1, vote.level + 1);
    G_AddUserQuote(tempbuf);

    Bsprintf(tempbuf, "PRESS F1 TO ACCEPT, F2 TO DECLINE");
    G_AddUserQuote(tempbuf);

    return false;
}

void Net_CancelVote()
{
    OSD_Printf("Canceling vote.\n");

    vote = votedata_t();
    for (int32_t ALL_PLAYERS(i)) g_player[i].gotvote = 0;

    uint8_t *pPacket = packbuf;
    *pPacket++       = PACKET_TYPE_MAP_VOTE_CANCEL;
    *pPacket++       = myconnectindex;

    sendPacketToAll(NETCHAN_CLIENTDATA, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);
}

// Return true if we blocked the cancel vote.
bool Net_GetCancelVote(int node, uint8_t *pPacket)
{
    int32_t       playerNum = *pPacket++;

    // To-Do: Make Net_CheckValidPlayerForNode.
    if (playerNum != g_netNodes[node].playerIdx)
    {
        OSD_Printf("%s: Player index doesn't match client node!\n", __func__);
        return true;  // Reject it.
    }

    if (vote.starter == playerNum)
    {
        vote             = votedata_t();
        int32_t numVotes = 0;

        for (int ALL_PLAYERS(i)) numVotes += g_player[i].gotvote;

        if (numVotes != numplayers)
            Bsprintf(tempbuf, "%s^00 HAS CANCELED THE VOTE", g_player[playerNum].user_name);
        else
            Bsprintf(tempbuf, "VOTE FAILED");

        G_AddUserQuote(tempbuf);

        for (int ALL_PLAYERS(i)) g_player[i].gotvote = 0;
    }

    return false;
}


void Net_SubmitMapVote(bool vote_yes)
{
    uint8_t *pPacket = packbuf;
    *pPacket++       = PACKET_TYPE_MAP_VOTE;
    *pPacket++       = myconnectindex;
    *pPacket++       = vote_yes;

    g_player[myconnectindex].gotvote = 1;
    G_AddUserQuote("VOTE CAST");

    sendPacketClientOrServer(NETCHAN_CLIENTDATA, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);
}

// Return true if we blocked a malformed vote packet.
bool Net_GetMapVote(int node, uint8_t *pPacket)
{
    int32_t playerNum = *pPacket++;
    if (playerNum != g_netNodes[node].playerIdx)
    {
        OSD_Printf("PACKET_TYPE_MAP_VOTE: Player index doesn't match client index!\n");
        return true;  // Reject it.
    }

    if ((vote.starter == myconnectindex || myconnectindex == connecthead) && g_player[playerNum].gotvote == 0)
    {
        g_player[playerNum].gotvote = 1;
        bool vote_yes               = pPacket++;
        if (vote_yes)
            vote.yes_votes++;

        Bsprintf(tempbuf, "CONFIRMED VOTE FROM %s", g_player[playerNum].user_name);
        G_AddUserQuote(tempbuf);
    }

    return false;
}

void Net_SendNewGame(uint32_t flags)
{
    if (numplayers < 2 || g_netMode != NET_SERVER)  // Only hosts should be allowed to do this.
        return;

    uint8_t *pPacket = packbuf;

    *pPacket++ = PACKET_TYPE_NEW_GAME;
    *pPacket++ = ud.m_level_number;
    *pPacket++ = ud.m_volume_number;
    *pPacket++ = ud.m_player_skill;
    *pPacket++ = ud.m_coop;
    B_BUF32(pPacket, ud.m_dmflags); pPacket += sizeof(int32_t);
    B_BUF32(pPacket, flags); pPacket += sizeof(int32_t);

    sendPacketToAll(NETCHAN_GAME, packbuf, pPacket - packbuf, ENET_PACKET_FLAG_RELIABLE);
}

static void Net_GetNewGame(uint8_t *pPacket)
{
    if (g_netMode == NET_SERVER)
    {
        OSD_Printf("PACKET_TYPE_NEW_GAME: SERVER SHOULDN'T GET THIS PACKET!\n");
        return;
    }

    if (vote.level != -1 || vote.episode != -1 || vote.starter != -1)
        G_AddUserQuote("VOTE SUCCEEDED");

    // Non-menu versions of these variables are handled by G_EnterLevel
    ud.m_level_number  = *pPacket++;
    ud.m_volume_number = *pPacket++;
    ud.m_player_skill  = *pPacket++;
    ud.m_coop          = *pPacket++;
    ud.m_dmflags       = (int32_t)B_UNBUF32(pPacket); pPacket += sizeof(int32_t);
    uint32_t flags = (uint32_t)B_UNBUF32(pPacket); pPacket += sizeof(int32_t);

    G_NewGame(flags | NEWGAME_FROMSERVER);
}

void Net_SendFragLimit(void)
{
    if(g_netMode != NET_SERVER)
        return;

    uint8_t *pPacket = packbuf;
    *pPacket++ = PACKET_TYPE_FRAGLIMIT_CHANGED;
    *pPacket++ = ud.fraglimit;

    sendPacketToAll(NETCHAN_SERVERDATA, packbuf, (int)(pPacket - packbuf), ENET_PACKET_FLAG_RELIABLE);
}

void Net_GetFragLimit(uint8_t *pPacket)
{
    ud.fraglimit = *pPacket++;
    Bsprintf(tempbuf, "FRAGLIMIT CHANGED TO %d", ud.fraglimit);
    G_AddUserQuote(tempbuf);
}

void Net_SendTimeLimit(void)
{
    if (g_netMode != NET_SERVER)
        return;

    uint8_t *pPacket = packbuf;
    *pPacket++       = PACKET_TYPE_TIMELIMIT_CHANGED;
    *pPacket++       = ud.timelimit;

    sendPacketToAll(NETCHAN_SERVERDATA, packbuf, (int)(pPacket - packbuf), ENET_PACKET_FLAG_RELIABLE);
}

void Net_GetTimeLimit(uint8_t *pPacket)
{
    ud.timelimit = *pPacket++;
    Bsprintf(tempbuf, "TIMELIMIT CHANGED TO %d", ud.timelimit);
    G_AddUserQuote(tempbuf);
}

void Net_SendLoadGame()
{
    uint8_t *pPacket = packbuf;
    *pPacket++ = PACKET_TYPE_LOAD_GAME;
    *pPacket++ = g_lastSaveSlot;
    *pPacket++ = myconnectindex;

    sendPacketClientOrServer(NETCHAN_CLIENTDATA, (uint8_t *)packbuf, (int)(pPacket-packbuf), ENET_PACKET_FLAG_RELIABLE);
}

// The slot and player come straight off the wire and end up in a filename, so don't trust them.
// pPacket points just past the type byte.
static bool Net_IsValidLoadGamePacket(const uint8_t *pPacket)
{
    const int slot = pPacket[0];
    const int who  = pPacket[1];
    return slot < (int)ARRAY_SIZE(ud.savegame) && who < MAXPLAYERS;
}

// Blocks in Net_WaitForPlayers via G_LoadPlayer, so on the server the packet must already have been relayed to the other clients
// before this is called. Otherwise they never start loading, never become ready, and the server waits on them forever.
// Only call with a packet that passed Net_IsValidLoadGamePacket.
void Net_GetLoadGame(uint8_t *pPacket)
{
    multiflag = 2;
    multiwhat = 0;
    multipos  = *pPacket++;
    multiwho  = *pPacket++;  //other: need to send in m/s mode because of possible re-transmit
    G_LoadPlayer(multipos);
    multiflag = 0;
}

void Net_EnterMessage()
{
    short hitstate, i, l;

    if (ud.gm & MODE_SENDTOWHOM)
    {
        if (g_chatPlayer != -1 || ud.multimode < 3)
        {
            int32_t j;

            tempbuf[0] = PACKET_TYPE_MESSAGE;
            tempbuf[1] = 0;  // Gets set to g_chatPlayer
            tempbuf[2] = 0;
            recbuf[0]  = 0;

            if (ud.multimode < 3)
                g_chatPlayer = 2;

            if (typebuf[0] == '/' && Btoupper(typebuf[1]) == 'M' && Btoupper(typebuf[2]) == 'E')
            {
                char buffer[MAXCHATLEN];

                i = 3, j = Bstrlen(typebuf);
                Bstrcpy(buffer, typebuf);
                while (i < j)
                {
                    typebuf[i - 3] = buffer[i];
                    i++;
                }
                typebuf[i - 3] = '\0';
                Bsprintf(recbuf, "^07* %s^07", g_player[myconnectindex].user_name);
            }
            else
            {
                Bsprintf(recbuf, "%s^07: ", g_player[myconnectindex].user_name);
            }

            Bstrcat(recbuf, typebuf);
            j         = Bstrlen(recbuf);
            recbuf[j] = 0;
            Bstrcat(tempbuf + 2, recbuf);

            if (g_chatPlayer >= ud.multimode)
            {
                ChatPipe_SendMessage(typebuf);
                tempbuf[1] = 255;

                sendPacketClientOrServer(NETCHAN_CHAT, (uint8_t *)&tempbuf[0], j + 2, ENET_PACKET_FLAG_RELIABLE);

                G_AddUserQuote(recbuf);
                quotebot += 8;
                l = G_GameTextLen(USERQUOTE_LEFTOFFSET, OSD_StripColors(tempbuf, recbuf));
                while (l > (ud.config.ScreenWidth - USERQUOTE_RIGHTOFFSET))
                {
                    l -= (ud.config.ScreenWidth - USERQUOTE_RIGHTOFFSET);
                    quotebot += 8;
                }
                quotebotgoal = quotebot;
            }
            else if (g_chatPlayer >= 0)
            {
                tempbuf[1] = (char)g_chatPlayer;
                sendPacketClientOrServer(NETCHAN_CHAT, (uint8_t *)&tempbuf[0], j + 2, ENET_PACKET_FLAG_RELIABLE);
            }

            g_chatPlayer = -1;
            ud.gm &= ~(MODE_TYPE | MODE_SENDTOWHOM);
        }
        else if (g_chatPlayer == -1)
        {
            int32_t ypos = 50;
            gametext(320 >> 1, ypos, "SEND MESSAGE TO...", 0, 2 + 8 + 16);
            ypos += 8;

            for (ALL_PLAYERS(i))
            {
                if (g_player[i].isBot)
                    continue;

                if (i == myconnectindex)
                {
                    minitextshade((320 >> 1) - 40 + 1, ypos + 1, "A/ENTER - ALL", 26, 0, 2 + 8 + 16);
                    minitext((320 >> 1) - 40, ypos, "A/ENTER - ALL", 0, 2 + 8 + 16);
                    ypos += 7;
                }
                else
                {
                    Bsprintf(buf, "      %d - %s", i + 1, g_player[i].user_name);
                    minitextshade((320 >> 1) - 40 - 6 + 1, ypos + 1, buf, 26, 0, 2 + 8 + 16);
                    minitext((320 >> 1) - 40 - 6, ypos, buf, 0, 2 + 8 + 16);
                    ypos += 7;
                }
            }

            minitextshade((320 >> 1) - 40 - 4 + 1, ypos + 1, "    ESC - Abort", 26, 0, 2 + 8 + 16);
            minitext((320 >> 1) - 40 - 4, ypos, "    ESC - Abort", 0, 2 + 8 + 16);
            ypos += 7;

            if (ud.screen_size > 0)
                ypos = 200 - 45;
            else
                ypos = 200 - 8;
            mpgametext(ypos, typebuf, 0, 2 + 8 + 16);

            if (KB_KeyWaiting())
            {
                i = KB_GetCh();

                if (i == 'A' || i == 'a' || i == 13)
                    g_chatPlayer = ud.multimode;
                else if (i >= '1' || i <= (ud.multimode + '1'))
                    g_chatPlayer = i - '1';
                else
                {
                    g_chatPlayer = ud.multimode;
                    if (i == 27)
                    {
                        ud.gm &= ~(MODE_TYPE | MODE_SENDTOWHOM);
                        g_chatPlayer = -1;
                    }
                    else
                        typebuf[0] = 0;
                }

                KB_ClearKeyDown(sc_1);
                KB_ClearKeyDown(sc_2);
                KB_ClearKeyDown(sc_3);
                KB_ClearKeyDown(sc_4);
                KB_ClearKeyDown(sc_5);
                KB_ClearKeyDown(sc_6);
                KB_ClearKeyDown(sc_7);
                KB_ClearKeyDown(sc_8);
                KB_ClearKeyDown(sc_A);
                KB_ClearKeyDown(sc_Escape);
                KB_ClearKeyDown(sc_Enter);
            }
        }
    }
    else
    {
        int32_t ypos;
        if (ud.screen_size > 1)
            ypos = 200 - 45;
        else
            ypos = 200 - 8;

        if (xdim >= 640 && ydim >= 480)
            ypos = scale(ypos, ydim, 200);
        hitstate = Net_EnterText(320 >> 1, ypos, typebuf, MAXCHATLEN, 1);

        if (hitstate == 1)
        {
            KB_ClearKeyDown(sc_Enter);
            if (Bstrlen(typebuf) == 0)
            {
                ud.gm &= ~(MODE_TYPE | MODE_SENDTOWHOM);
                return;
            }
            if (ud.automsg)
            {
                if (SHIFTS_IS_PRESSED)
                    g_chatPlayer = -1;
                else
                    g_chatPlayer = ud.multimode;
            }
            ud.gm |= MODE_SENDTOWHOM;
        }
        else if (hitstate == -1)
            ud.gm &= ~(MODE_TYPE | MODE_SENDTOWHOM);
        else
            pub = NUMPAGES;
    }
}

void Net_SendQuit(void)
{
    if (netQuitSend)
    {
        //game.cpp@app_crashhandler() calls Net_SendQuit(). It has been called already when the crash has happen within Net_SendQuit().
        //Abort the second call
        return;
    }
    netQuitSend = 1;
    if (g_gameQuit == 0 && (numplayers > 1))
    {
        if (ud.gm & MODE_GAME)
        {
            quittimer  = (int32_t)totalclock + (CLOCKTICKSPERSECOND * 2);
            g_gameQuit = 1;
        }
        else
        {
            // Not simulating (bonus screen, loading, etc), so there's no tick to align the quit to. Just leave.
            // G_GameExit -> Net_Disconnect tells the other side:
            //   - Client leaving: the server gets ENET_EVENT_TYPE_DISCONNECT and queues SK_GAMEQUIT for us (Net_QueuePlayerQuit).
            //   - Host leaving: clients get DISCONNECT with DISC_SERVER_QUIT and drop back to single player.
            G_GameExit(" ");
        }
    }
    else if (numplayers < 2)
        G_GameExit(" ");
}

void Net_CheckPlayerQuit(int i)
{
    if (TEST_SYNC_KEY(g_player[i].inputBits->bits, SK_GAMEQUIT) == 0)
        return;

    G_CloseDemoWrite();

    // If we're the master, keep executing until all slaves can get the packet.
    if (i == connecthead)
        return;

    if (i == myconnectindex)
        G_GameExit(" ");

    if (screenpeek == i)
    {
        screenpeek = G_GetNextPlayer(i);
        if (screenpeek < 0)
            screenpeek = connecthead;
    }

    // Remove their connection
    g_player[i].connected = 0;

    numplayers--;
    ud.multimode--;

    if (numplayers < 2)
        S_PlaySound(GENERIC_AMBIENCE17);

    pub = NUMPAGES;
    pus = NUMPAGES;
    G_UpdateScreenArea();

    P_QuickKill(g_player[i].ps);
    A_DeleteSprite(g_player[i].ps->i);

    VLOG_F(LOG_NET, "Player %d Disconnected. (%s)", i, g_player[i].user_name);
    Bsprintf(buf, "%s^00 is history!", g_player[i].user_name);
    G_AddUserQuote(buf);
    Bstrcpy(apStrings[QUOTE_RESERVED2], buf);

    if (vote.starter == i)
    {
        for (ALL_PLAYERS(i)) g_player[i].gotvote = 0;

        vote = votedata_t();
    }

    g_player[myconnectindex].ps->ftq = QUOTE_RESERVED2, g_player[myconnectindex].ps->fta = 180;
}

void Net_EndOfLevel(bool secret)
{
    if (/*(myconnectindex != connecthead) ||*/ oldnet_predicting)
        return;

    ud.gm = MODE_EOL;

    if (secret)
    {
        ud.from_bonus = ud.level_number + 1;

        if (ud.secretlevel > 0 && ud.secretlevel < MAXLEVELS)
            ud.level_number = ud.secretlevel - 1;
    }
    else if (ud.from_bonus)
    {
        ud.level_number = ud.from_bonus;
        ud.from_bonus   = 0;
    }
    else
    {
        ud.level_number++;

        if (ud.level_number > MAXLEVELS - 1)
            ud.level_number = 0;
    }

#if 0  // [JM] Disabled for Duke64 TC compat. Might break other things, but here's hoping it does not.
    packbuf[0] = PACKET_TYPE_EOL;
    packbuf[1] = ud.level_number;
    packbuf[2] = ud.from_bonus;
    packbuf[3] = ud.secretlevel;

    int i;
    for (ALL_CLIENTS(i))
    {
        if (i != myconnectindex) mmulti_sendpacket(i, (unsigned char*)packbuf, 4);
        if (myconnectindex != connecthead) break; //slaves in M/S mode only send to master
    }
#endif
}

void Net_WaitForPlayers()
{
    int i;

    if (numplayers < 2)
        return;

    g_player[myconnectindex].playerreadyflag++;
    packbuf[0] = PACKET_TYPE_PLAYER_READY;
    if (g_netMode == NET_CLIENT)
        sendPacketToServer(NETCHAN_CLIENTDATA, packbuf, 1, ENET_PACKET_FLAG_RELIABLE);

    auto oldPal = g_player[myconnectindex].ps->palette;
    P_SetGamePalette(g_player[myconnectindex].ps, TITLEPAL, 11);

    while (1)
    {
        //if (quitevent) G_GameExit(""); // This sucks
        gameHandleEvents();

        if (!engineFPSLimit())
            continue;

        G_DrawScreenWithText(BETASCREEN, NULL, NULL, "WAITING FOR PLAYERS");

        rotatesprite(160 << 16, (104) << 16, 60 << 10, 0, DUKENUKEM, 0, 0, 2 + 8, 0, 0, xdim - 1, ydim - 1);
        rotatesprite(160 << 16, (129) << 16, 30 << 11, 0, THREEDEE, 0, 0, 2 + 8, 0, 0, xdim - 1, ydim - 1);
        if (PLUTOPAK)  // JBF 20030804
            rotatesprite(160 << 16, (151) << 16, 30 << 11, 0, PLUTOPAKSPRITE + 1, 0, 0, 2 + 8, 0, 0, xdim - 1, ydim - 1);

        //if (myconnectindex == connecthead)
        {
            int ypos = 16;
            gametext(8, ypos, "^12Player Status:", -127, 2);
            for (ALL_CLIENTS(i))
            {
                ypos += 8;
                gametext(8, ypos, g_player[i].user_name, -127, 2);

                if (g_player[i].playerreadyflag >= g_player[myconnectindex].playerreadyflag)
                    gametext(107, ypos, "^7- ^8Ready!", -127, 2);
                else
                    gametext(107, ypos, "^7- ^10Loading", -127, 2);
            }
        }

        //G_PrintGameQuotes();

        videoNextPage();

        // Check if ready, if not, break from loop.
        for (ALL_CLIENTS(i))
        {
            if (g_player[i].playerreadyflag < g_player[myconnectindex].playerreadyflag)
                break;

            //slaves in M/S mode only wait for master
            if (myconnectindex != connecthead)
            {
                i = -1;  // we're a slave
                break;
            }
        }

        // -1 Means we iterated through all players without breaking in above loop. All players ready.
        if (i <= -1)
        {
            // master sends ready packet once it hears from all slaves
            if (g_netMode == NET_SERVER)
            {
                packbuf[0] = PACKET_TYPE_PLAYER_READY;
                sendPacketToAll(NETCHAN_CLIENTDATA, packbuf, 1, ENET_PACKET_FLAG_RELIABLE);
            }

            P_SetGamePalette(g_player[myconnectindex].ps, oldPal, 11);
            return;
        }
    }
}

static void Net_AddUnlagTickToPacket(int *j, int playerNum, int tick)
{
    B_BUF32(&packbuf[(*j)], g_tickData[tick & (MOVEFIFOSIZ - 1)].unlagTick[playerNum]);
    (*j) += sizeof(int32_t);
}

static void Net_GetUnlagTickFromPacket(uint8_t *pPacket, int *j, int playerNum, int tick)
{
    if (playerNum != myconnectindex)
        g_tickData[tick & (MOVEFIFOSIZ - 1)].unlagTick[playerNum] = (int32_t)B_UNBUF32(&pPacket[*j]);
    
    (*j) += sizeof(int32_t);
}

// settings is this player's settings for the tick. It's only written if nsyn's extbits has EXTBIT_SETTINGS set, and is appended after the input.
static void Net_AddPlayerInputToPacket(int *j, int playerNum, input_t *osyn, input_t *nsyn, const playerSettings_t *settings)
{
    int inputFlagsPos = (*j)++;
    int extFlagsPos   = (*j)++;

    packbuf[inputFlagsPos] = 0;
    packbuf[extFlagsPos]   = 0;

    if (nsyn[playerNum].fvel != osyn[playerNum].fvel)
    {
        B_BUF16(&packbuf[(*j)], nsyn[playerNum].fvel);
        (*j) += sizeof(int16_t);
        packbuf[inputFlagsPos] |= 1;
    }
    if (nsyn[playerNum].svel != osyn[playerNum].svel)
    {
        B_BUF16(&packbuf[(*j)], nsyn[playerNum].svel);
        (*j) += sizeof(int16_t);
        packbuf[inputFlagsPos] |= 2;
    }
    if (nsyn[playerNum].q16avel != osyn[playerNum].q16avel)
    {
        B_BUF32(&packbuf[(*j)], nsyn[playerNum].q16avel);
        (*j) += sizeof(fix16_t);
        packbuf[inputFlagsPos] |= 4;
    }
    if (nsyn[playerNum].q16horz != osyn[playerNum].q16horz)
    {
        B_BUF32(&packbuf[(*j)], nsyn[playerNum].q16horz);
        (*j) += sizeof(fix16_t);
        packbuf[inputFlagsPos] |= 8;
    }

    if ((nsyn[playerNum].bits ^ osyn[playerNum].bits) & 0x000000ff)
        packbuf[(*j)++] = (nsyn[playerNum].bits & 255), packbuf[inputFlagsPos] |= 16;
    if ((nsyn[playerNum].bits ^ osyn[playerNum].bits) & 0x0000ff00)
        packbuf[(*j)++] = ((nsyn[playerNum].bits >> 8) & 255), packbuf[inputFlagsPos] |= 32;
    if ((nsyn[playerNum].bits ^ osyn[playerNum].bits) & 0x00ff0000)
        packbuf[(*j)++] = ((nsyn[playerNum].bits >> 16) & 255), packbuf[inputFlagsPos] |= 64;
    if ((nsyn[playerNum].bits ^ osyn[playerNum].bits) & 0xff000000)
        packbuf[(*j)++] = ((nsyn[playerNum].bits >> 24) & 255), packbuf[inputFlagsPos] |= 128;

    if ((nsyn[playerNum].extbits ^ osyn[playerNum].extbits) & 0x000000ff)
        packbuf[(*j)++] = (nsyn[playerNum].extbits & 255), packbuf[extFlagsPos] |= 1;
    if ((nsyn[playerNum].extbits ^ osyn[playerNum].extbits) & 0x0000ff00)
        packbuf[(*j)++] = ((nsyn[playerNum].extbits >> 8) & 255), packbuf[extFlagsPos] |= 2;
    if ((nsyn[playerNum].extbits ^ osyn[playerNum].extbits) & 0x00ff0000)
        packbuf[(*j)++] = ((nsyn[playerNum].extbits >> 16) & 255), packbuf[extFlagsPos] |= 4;
    if ((nsyn[playerNum].extbits ^ osyn[playerNum].extbits) & 0xff000000)
        packbuf[(*j)++] = ((nsyn[playerNum].extbits >> 24) & 255), packbuf[extFlagsPos] |= 8;

    // The receiver rebuilds our extbits from the deltas above, so it knows a settings block follows when it sees EXTBIT_SETTINGS set.
    if (nsyn[playerNum].extbits & EXTBIT_SETTINGS)
        Net_AddSettingsToPacket(j, *settings);
}

// tick is the tick data entry the input is being stored for. Its settings entry for playerNum is always overwritten.
static void Net_GetPlayerInputFromPacket(uint8_t *pPacket, int *j, int playerNum, input_t *osyn, input_t *nsyn, tickData_t *tick)
{
    uint8_t inputFlags = pPacket[(*j)++];
    uint8_t extFlags   = pPacket[(*j)++];

    if (playerNum == myconnectindex)
    {
        if (inputFlags & 1)
            (*j) += sizeof(int16_t);
        if (inputFlags & 2)
            (*j) += sizeof(int16_t);
        if (inputFlags & 4)
            (*j) += sizeof(fix16_t);
        if (inputFlags & 8)
            (*j) += sizeof(fix16_t);

        if (inputFlags & 16)
            (*j)++;
        if (inputFlags & 32)
            (*j)++;
        if (inputFlags & 64)
            (*j)++;
        if (inputFlags & 128)
            (*j)++;

        // Decode extbits the same way the receive path below does, so we know whether a settings block follows.
        // The delta base for our own player is the previous tick's local input.
        uint32_t extbits = osyn[playerNum].extbits;
        if (extFlags & 1)
            extbits = (extbits & 0xffffff00) | pPacket[(*j)++];
        if (extFlags & 2)
            extbits = (extbits & 0xffff00ff) | ((uint32_t)pPacket[(*j)++] << 8);
        if (extFlags & 4)
            extbits = (extbits & 0xff00ffff) | ((uint32_t)pPacket[(*j)++] << 16);
        if (extFlags & 8)
            extbits = (extbits & 0x00ffffff) | ((uint32_t)pPacket[(*j)++] << 24);

        // Our own settings are already in our tick data (attached locally), so just skip past the echo.
        if (extbits & EXTBIT_SETTINGS)
            (*j) += PLAYERSETTINGS_PACKETSIZE;

        return;
    }

    nsyn[playerNum] = osyn[playerNum];

    if (inputFlags & 1)
    {
        nsyn[playerNum].fvel = (short)B_UNBUF16(&pPacket[(*j)]);
        (*j) += sizeof(int16_t);
    }
    if (inputFlags & 2)
    {
        nsyn[playerNum].svel = (short)B_UNBUF16(&pPacket[(*j)]);
        (*j) += sizeof(int16_t);
    }
    if (inputFlags & 4)
    {
        nsyn[playerNum].q16avel = (fix16_t)B_UNBUF32(&pPacket[(*j)]);
        (*j) += sizeof(fix16_t);
    }
    if (inputFlags & 8)
    {
        nsyn[playerNum].q16horz = (fix16_t)B_UNBUF32(&pPacket[(*j)]);
        (*j) += sizeof(fix16_t);
    }

    if (inputFlags & 16)
        nsyn[playerNum].bits = ((nsyn[playerNum].bits & 0xffffff00) | ((int)pPacket[(*j)++]));
    if (inputFlags & 32)
        nsyn[playerNum].bits = ((nsyn[playerNum].bits & 0xffff00ff) | ((int)pPacket[(*j)++]) << 8);
    if (inputFlags & 64)
        nsyn[playerNum].bits = ((nsyn[playerNum].bits & 0xff00ffff) | ((int)pPacket[(*j)++]) << 16);
    if (inputFlags & 128)
        nsyn[playerNum].bits = ((nsyn[playerNum].bits & 0x00ffffff) | ((int)pPacket[(*j)++]) << 24);

    if (extFlags & 1)
        nsyn[playerNum].extbits = ((nsyn[playerNum].extbits & 0xffffff00) | ((int)pPacket[(*j)++]));
    if (extFlags & 2)
        nsyn[playerNum].extbits = ((nsyn[playerNum].extbits & 0xffff00ff) | ((int)pPacket[(*j)++]) << 8);
    if (extFlags & 4)
        nsyn[playerNum].extbits = ((nsyn[playerNum].extbits & 0xff00ffff) | ((int)pPacket[(*j)++]) << 16);
    if (extFlags & 8)
        nsyn[playerNum].extbits = ((nsyn[playerNum].extbits & 0x00ffffff) | ((int)pPacket[(*j)++]) << 24);

    // extbits is fully rebuilt at this point. If EXTBIT_SETTINGS is set, a settings block follows.
    // When it isn't set, the settings slot is stale and is never read, since the simulation checks the bit first.
    if (nsyn[playerNum].extbits & EXTBIT_SETTINGS)
        Net_GetSettingsFromPacket(pPacket, j, tick->settings[playerNum]);

    g_player[playerNum].inputTick++;

    // The host quit. Don't leave from here: we're in the middle of parsing a packet inside Net_ClientGetPackets' event loop, and leaving destroys g_netHost.
    // Net_ClientGetPackets checks this once the packet is finished and leaves safely.
    if (TEST_SYNC_KEY(nsyn[playerNum].bits, SK_GAMEQUIT) && (playerNum == connecthead) && (playerNum != myconnectindex))
        g_netHostLeft = true;
}

// Server only. Passes a client's packet on to everyone else.
static void Net_RelayClientData(ENetEvent &event)
{
    event.peer->state = ENET_PEER_STATE_DISCONNECTED;  // Don't re-send to peer who gave us this packet.
    sendPacketToAll_NoModify(event.channelID, event.packet->data, event.packet->dataLength, ENET_PACKET_FLAG_RELIABLE);
    event.peer->state = ENET_PEER_STATE_CONNECTED;
}

// Client data that must be relayed to other clients. (Ready status, names, votes, etc.)
void Net_ParseClientData(ENetEvent &event)
{
    uint8_t      *pPacket = event.packet->data;
    int32_t const length  = event.packet->dataLength;
    int32_t       node    = pPacket[length - 1];

    if (g_netMode == NET_SERVER)  // If the client tries to fuck on us by spoofing the node index, snap it back to where it should be.
        node = pPacket[length - 1] = getNodeIndexFromPeer(event.peer);

    bool cancelResend = false;

    switch (*pPacket++)
    {
        case PACKET_TYPE_PLAYER_READY:
            {
                int32_t playerNum = g_netNodes[node].playerIdx;
                if (g_player[playerNum].playerreadyflag == 0)
                    LOG_F(INFO, "Player %d is ready", playerNum);

                g_player[playerNum].playerreadyflag++;

                break;
            }

        case PACKET_TYPE_USER_MAP:
            // length - 1: the last byte of the packet is the node index, not part of the map name.
            cancelResend = Net_GetUserMap(event.packet->data, length - 1, pPacket);
            break;

        case PACKET_TYPE_PLAYER_NAME:
            // Todo: Validate player index and node index, if they don't match, cancel retransmit and ignore the packet.
            cancelResend = Net_GetPlayerName(node, event.packet->data, length - 1, pPacket);  // length - 1: the last byte is the node index.
            break;

        // PACKET_TYPE_PLAYER_OPTIONS and PACKET_TYPE_WEAPON_CHOICE no longer travel as standalone packets.
        // They ride along with player input so they apply on the same tick everywhere. See Net_AttachQueuedSettingsToTick.

        case PACKET_TYPE_MAP_VOTE_INITIATE:  // call map vote
            cancelResend = Net_GetInitiateVote(node, pPacket);
            break;

        case PACKET_TYPE_MAP_VOTE_CANCEL:
            cancelResend = Net_GetCancelVote(node, pPacket);
            break;

        case PACKET_TYPE_MAP_VOTE:
            cancelResend = Net_GetMapVote(node, pPacket);
            break;

        case PACKET_TYPE_RTS:
            Net_GetRTS(pPacket);
            break;

        case PACKET_TYPE_LOAD_GAME:
            // type, slot, player, and the trailing node byte.
            if (length >= 4 && Net_IsValidLoadGamePacket(pPacket))
            {
                // Relay first. Loading blocks in Net_WaitForPlayers, and the other clients have to get this before then.
                if (g_netMode == NET_SERVER)
                    Net_RelayClientData(event);

                cancelResend = true;  // Already relayed (or invalid, in which case it shouldn't be).
                Net_GetLoadGame(pPacket);
            }
            else
                cancelResend = true;
            break;
    }

    if (g_netMode == NET_SERVER && !cancelResend)
        Net_RelayClientData(event);
}

// Fraglimits, time limits, etc. from server to clients.
void Net_ParseServerData(ENetEvent &event)
{
    uint8_t      *pPacket = event.packet->data;
    //int32_t const length  = event.packet->dataLength;
    switch (*pPacket++)
    {
        // To-Do: Handle server data packets here.
        case PACKET_TYPE_PING:
            Net_GetPing(pPacket);
            break;
        case PACKET_TYPE_FRAGLIMIT_CHANGED:
            Net_GetFragLimit(pPacket);
            break;
        case PACKET_TYPE_TIMELIMIT_CHANGED:
            Net_GetTimeLimit(pPacket);
            break;
    }
}

void Net_ParseChat(ENetEvent &event)
{
    // Packet layout: [0] PACKET_TYPE_MESSAGE, [1] target player (255 = everyone), [2...] text (not null terminated).
    uint8_t      *pData  = event.packet->data;
    int32_t const length = event.packet->dataLength;

    if (length < 2)
        return;

    uint8_t *pPacket = pData;

    switch (*pPacket++)
    {
        case PACKET_TYPE_MESSAGE:
            {
                // pPacket now points at the target byte, and the text starts at pPacket + 1.
                const int target = pPacket[0];

                // Clients should only send to server.
                if (g_netMode == NET_SERVER)
                {
                    if (target == 255)
                    {
                        //Master re-transmits message to all others
                        event.peer->state = ENET_PEER_STATE_DISCONNECTED;  // Don't re-send to peer who gave us this packet.
                        sendPacketToAll(NETCHAN_CHAT, pData, length, ENET_PACKET_FLAG_RELIABLE);
                        event.peer->state = ENET_PEER_STATE_CONNECTED;
                    }
                    else if (target != myconnectindex)
                    {
                        //Master re-transmits message not intended for master
                        int node = getNodeIndexFromPlayerNum(target);
                        if(node > -1)
                            sendPacketToClient(node, NETCHAN_CHAT, pData, length, ENET_PACKET_FLAG_RELIABLE);
                        break;
                    }
                }

                // The text isn't null terminated on the wire, so copy exactly what was sent.
                int32_t textLen = length - 2;
                if (textLen > (int32_t)sizeof(recbuf) - 1)
                    textLen = (int32_t)sizeof(recbuf) - 1;
                Bmemcpy(recbuf, pPacket + 1, textLen);
                recbuf[textLen] = 0;

                G_AddUserQuote(recbuf);
                S_PlaySound(EXITMENUSOUND);

                pus = NUMPAGES;
                pub = NUMPAGES;
            }
    }
}

void Net_ServerGetPackets(void)
{
    ENetEvent event;
    while (enet_host_check_events(g_netHost, &event) > 0)
    {
        // -1 (or anything out of range) means this peer never got a node, so it has no valid g_netNodes entry.
        const int32_t node      = getNodeIndexFromPeer(event.peer);
        // A peer's data starts out NULL, which reads as node 0 (the host). Make sure the node really belongs to this peer.
        const bool    nodeValid = node >= 0 && node < MAXPLAYERS && g_netNodes[node].peer == event.peer;
        // If we add support for multiple players per node, this will need to be changed or removed.
        const int other = nodeValid ? g_netNodes[node].playerIdx : -1;

        switch (event.type)
        {
            case ENET_EVENT_TYPE_CONNECT:
                event.peer->data = (void *)(intptr_t)-1;
                enet_peer_disconnect_now(event.peer, DISC_SERVER_NOJOIN);
                break;
            case ENET_EVENT_TYPE_DISCONNECT:
                // Graceful quit, timeout, or the connection dropped. If the player already sent SK_GAMEQUIT this does nothing.
                // Otherwise it injects the quit into their input stream so every peer removes them on the same tick.
                if (nodeValid)
                {
                    Net_QueuePlayerQuit(node);
                    g_netNodes[node].peer = NULL;
                }
                event.peer->data = (void *)(intptr_t)-1;
                break;
            case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
                if (nodeValid)
                {
                    OSD_Printf("%s timed out.\n", g_player[other].user_name);
                    Net_QueuePlayerQuit(node);
                    g_netNodes[node].peer = NULL;
                }
                event.peer->data = (void *)(intptr_t)-1;
                break;
            case ENET_EVENT_TYPE_RECEIVE:
                {
                    if (!nodeValid)
                    {
                        enet_packet_destroy(event.packet);
                        break;
                    }

                    lastpackettime        = (int32_t)totalclock;

                    uint8_t *pPacket      = (uint8_t *)event.packet->data;
                    if (event.channelID == NETCHAN_GAME)
                    {
                        switch (*pPacket++)
                        {
                            // Todo: Handle game packets from clients here.
                            case PACKET_TYPE_SLAVE_TO_MASTER:  //[1] (receive slave sync buffer)
                                {
                                    // Their quit is already in the stream. Anything after it must not be added, or inputTick would run past it.
                                    if (g_netNodes[node].quitQueued)
                                        break;

                                    int j = 0;

                                    input_t *osyn, *nsyn;
                                    // Todo: inputTick should be part of the node, not the player.
                                    osyn = (input_t *)&g_tickData[(g_player[other].inputTick - 1) & (MOVEFIFOSIZ - 1)].playerInput;
                                    nsyn = (input_t *)&g_tickData[(g_player[other].inputTick) & (MOVEFIFOSIZ - 1)].playerInput;

                                    if (!DMFLAGS_TEST(DMFLAG_DISABLEUNLAGGED))
                                        Net_GetUnlagTickFromPacket(pPacket, &j, other, g_player[other].inputTick);

                                    // Must be taken before the call, since it advances inputTick.
                                    tickData_t *tick = &g_tickData[g_player[other].inputTick & (MOVEFIFOSIZ - 1)];
                                    Net_GetPlayerInputFromPacket(pPacket, &j, other, osyn, nsyn, tick);
                                    Net_GetSyncInfoFromPacket(pPacket, &j, other);

                                    // They told us they're quitting. This is the authoritative tick, so a later DISCONNECT event mustn't inject another.
                                    if (TEST_SYNC_KEY(tick->playerInput[other].bits, SK_GAMEQUIT))
                                        g_netNodes[node].quitQueued = true;
                                    break;
                                }
                        }
                    }
                    else if (event.channelID == NETCHAN_CLIENTDATA)
                    {
                        Net_ParseClientData(event);
                    }
                    else if (event.channelID == NETCHAN_CHAT)
                    {
                        Net_ParseChat(event);
                    }

                    enet_packet_destroy(event.packet);
                    g_player[other].ping = (event.peer->lastRoundTripTime + event.peer->roundTripTime) / 2;
                    break;
                }
            case ENET_EVENT_TYPE_NONE: break;
        }
    }
}

static void Net_ClientGetPackets(void)
{
    ENetEvent event;
    while (enet_host_check_events(g_netHost, &event) > 0)
    {
        switch (event.type)
        {
            case ENET_EVENT_TYPE_CONNECT: break;
            case ENET_EVENT_TYPE_DISCONNECT:
                LOG_F(INFO, "Disconnected from server, reason: %s", event.data < (sizeof(g_disconnectReasons) / sizeof(g_disconnectReasons[0])) ? g_disconnectReasons[event.data] : "Unknown");

                // Same as the host quitting: show the scores and go back to the menu.
                g_netHostLeft = false;
                Net_Disconnect(true);
                return;
            case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
                G_AddUserQuote("Connection to server timed out.");
                g_netHostLeft = false;
                Net_Disconnect(true);
                return;

            case ENET_EVENT_TYPE_RECEIVE:
                {
                    lastpackettime        = (int32_t)totalclock;

                    uint8_t *pPacket      = (uint8_t *)event.packet->data;

                    if (event.channelID == NETCHAN_GAME)
                    {
                        switch (*pPacket++)
                        {
                            case PACKET_TYPE_MASTER_TO_SLAVE:  //[0] (receive master sync buffer)
                                {
                                    if (myconnectindex == connecthead)
                                    {
                                        OSD_Printf("PACKET_TYPE_MASTER_TO_SLAVE: MASTER SHOULDN'T GET THIS PACKET!\n");
                                        break;
                                    }

                                    input_t *osyn, *nsyn;
                                    osyn = (input_t *)&g_tickData[(g_player[connecthead].inputTick - 1) & (MOVEFIFOSIZ - 1)].playerInput;
                                    nsyn = (input_t *)&g_tickData[(g_player[connecthead].inputTick) & (MOVEFIFOSIZ - 1)].playerInput;

                                    // Every player in this packet is for the same tick. Fixed here since connecthead's inputTick advances inside the loop.
                                    tickData_t *tick = &g_tickData[g_player[connecthead].inputTick & (MOVEFIFOSIZ - 1)];

                                    char playerCount = pPacket[0];
                                    int  j           = 1;

                                    for (int32_t i = 0; i < playerCount; i++)
                                    {
                                        int32_t playerNum = pPacket[j++];

                                        //Fix timers and buffer/jitter value
                                        int32_t minlag = (int32_t)((signed char)pPacket[j++]);

                                        // TODO: Move server inputTick, minLag, and lastSyncTick into its own structure.
                                        // This will be a neccessary change when we implement dedicated server support, since the server will have no player associated with it.
                                        // not to mention a player will eventually be able to occupy node 0 aka connecthead, which is currently reserved for the server.
                                        if (((g_player[connecthead].inputTick & (TIMERUPDATESIZ - 1)) == 0) && (playerNum == myconnectindex))
                                            otherminlag = minlag;

                                        if (!DMFLAGS_TEST(DMFLAG_DISABLEUNLAGGED))
                                            Net_GetUnlagTickFromPacket(pPacket, &j, playerNum, g_player[playerNum].inputTick);

                                        Net_GetPlayerInputFromPacket(pPacket, &j, playerNum, osyn, nsyn, tick);
                                    }

                                    Net_GetSyncInfoFromPacket(pPacket, &j, connecthead);

                                    sendTick++;

                                    break;
                                }

                            case PACKET_TYPE_NEW_GAME:
                                {
                                    Net_GetNewGame(pPacket);
                                    break;
                                }
                            case PACKET_TYPE_EOL:
                                {
                                    ud.gm           = MODE_EOL;
                                    ud.level_number = pPacket[1];
                                    ud.from_bonus   = pPacket[2];
                                    ud.secretlevel  = pPacket[3];
                                    break;
                                }
                        }
                    }
                    else if (event.channelID == NETCHAN_CLIENTDATA)
                    {
                        Net_ParseClientData(event);
                    }
                    else if (event.channelID == NETCHAN_SERVERDATA)
                    {
                        Net_ParseServerData(event);
                    }
                    else if (event.channelID == NETCHAN_CHAT)
                    {
                        Net_ParseChat(event);
                    }

                    enet_packet_destroy(event.packet);

                    // The host quit (parsed from their input). Now that the packet is done with, it's safe to tear down ENet.
                    if (g_netHostLeft)
                    {
                        g_netHostLeft = false;
                        LOG_F(INFO, "Host has terminated the game.");
                        Net_Disconnect(true);  // Disconnects, shows the scores, and returns to the main menu.
                        return;
                    }
                    break;
                }
            case ENET_EVENT_TYPE_NONE: break;
        }
    }
}

void Net_HandleInput(void)
{
    int i, j;
    //    short who;
    input_t *osyn, *nsyn;

    if (quickExit == 0 && KB_KeyPressed(sc_LeftControl) && KB_KeyPressed(sc_LeftAlt) && KB_KeyPressed(sc_Delete))
    {
        quickExit = 1;
        G_GameExit("Quick Exit.");
    }

    Net_GetPackets();

    // Getting too far ahead of the game's tick, hold.
    if (g_player[myconnectindex].inputTick - gameTick >= 100)
        return;

    // Put our local input into the FIFO to be processed by P_ProcessInput and such.
    nsyn  = &g_tickData[g_player[myconnectindex].inputTick & (MOVEFIFOSIZ - 1)].playerInput[myconnectindex];
    *nsyn = netInput;

    // Insert gametick being witnessed into tick fifo here for hitscan rollback.
    g_tickData[g_player[myconnectindex].inputTick & (MOVEFIFOSIZ - 1)].unlagTick[myconnectindex] = gameTick;

    // Attach any queued settings change (weapon order, team, etc) to this tick. Sets EXTBIT_SETTINGS on our input if there is one.
    Net_AttachQueuedSettingsToTick(&g_tickData[g_player[myconnectindex].inputTick & (MOVEFIFOSIZ - 1)], myconnectindex);

    g_player[myconnectindex].inputTick++;

#if 0
    if (ud.multimode > 1 && (myconnectindex == connecthead))
    {
        for (ALL_PLAYERS(i))
        {
            if (g_player[i].isBot)
            {
                nsyn = &g_tickData[g_player[i].inputTick & (MOVEFIFOSIZ - 1)].playerInput[i];
                DukeBot_GetInput(i, nsyn);
                g_player[i].inputTick++;
            }
        }
    }
#endif

    if (numplayers < 2)
        return;

    for (ALL_CLIENTS(i))
        if (i != myconnectindex)
        {
            int32_t lag        = (g_player[myconnectindex].inputTick - 1) - g_player[i].inputTick;
            g_player[i].minLag = min(g_player[i].minLag, lag);
            mymaxlag           = max(mymaxlag, lag);
        }

    if (((g_player[myconnectindex].inputTick - 1) & (TIMERUPDATESIZ - 1)) == 0)
    {
        i        = mymaxlag - bufferjitter;
        mymaxlag = 0;
        if (i > 0)
            bufferjitter += ((2 + i) >> 2);
        else if (i < 0)
            bufferjitter -= ((2 - i) >> 2);
    }

    // Master/Slave
    if (g_netMode == NET_CLIENT)  //Slave
    {
        //Fix timers and buffer/jitter value
        if (((g_player[myconnectindex].inputTick - 1) & (TIMERUPDATESIZ - 1)) == 0)
        {
            // [JM] I wish this wasn't so fucking cryptic.
            i = g_player[connecthead].minLag - otherminlag;
            if (klabs(i) > 2)
            {
                if (klabs(i) > 8)
                {
                    if (i < 0)
                        i++;
                    i >>= 1;
                }
                else
                {
                    if (i < 0)
                        i = -1;
                    if (i > 0)
                        i = 1;
                }
                totalclock -= TICSPERFRAME * i;
                otherminlag += i;
            }

            for (ALL_CLIENTS(i)) g_player[i].minLag = 0x7fffffff;
        }

        packbuf[0] = PACKET_TYPE_SLAVE_TO_MASTER;
        j          = 1;

        osyn = (input_t *)&g_tickData[(g_player[myconnectindex].inputTick - 2) & (MOVEFIFOSIZ - 1)].playerInput[myconnectindex];
        nsyn = (input_t *)&g_tickData[(g_player[myconnectindex].inputTick - 1) & (MOVEFIFOSIZ - 1)].playerInput[myconnectindex];

        if (!DMFLAGS_TEST(DMFLAG_DISABLEUNLAGGED))
            Net_AddUnlagTickToPacket(&j, myconnectindex, g_player[myconnectindex].inputTick - 1);

        // The tick we're sending is the one we just attached settings to (inputTick - 1).
        tickData_t *sendTickData = &g_tickData[(g_player[myconnectindex].inputTick - 1) & (MOVEFIFOSIZ - 1)];
        Net_AddPlayerInputToPacket(&j, 0, osyn, nsyn, &sendTickData->settings[myconnectindex]);
        Net_AddSyncInfoToPacket(&j);

        sendPacketToServer(NETCHAN_GAME, packbuf, j, ENET_PACKET_FLAG_RELIABLE);
        enet_host_flush(g_netHost);  // Send immediately instead of waiting for the next enet_host_service.
        return;
    }

    while (1)  //Master
    {
        for (ALL_CLIENTS(i))
            if (g_player[i].inputTick <= sendTick)
                return;

        osyn = (input_t *)&g_tickData[(sendTick - 1) & (MOVEFIFOSIZ - 1)].playerInput;
        nsyn = (input_t *)&g_tickData[(sendTick) & (MOVEFIFOSIZ - 1)].playerInput;

        //MASTER -> SLAVE packet
        packbuf[0] = PACKET_TYPE_MASTER_TO_SLAVE;

        j                = 2;
        char playerCount = 0;
        for (ALL_CLIENTS(i))
        {
            packbuf[j++] = i;  // Player Index

            //Fix timers and buffer/jitter value
            packbuf[j++] = min(max(g_player[i].minLag, -128), 127);
            if ((sendTick & (TIMERUPDATESIZ - 1)) == 0)
                g_player[i].minLag = 0x7fffffff;

            if (!DMFLAGS_TEST(DMFLAG_DISABLEUNLAGGED))
                Net_AddUnlagTickToPacket(&j, i, sendTick);

            tickData_t *masterTick = &g_tickData[sendTick & (MOVEFIFOSIZ - 1)];
            Net_AddPlayerInputToPacket(&j, i, osyn, nsyn, &masterTick->settings[i]);
            playerCount++;
        }
        packbuf[1] = playerCount;

        Net_AddSyncInfoToPacket(&j);  // Must always be at the end of the packet.

        sendPacketToAll(NETCHAN_GAME, packbuf, j, ENET_PACKET_FLAG_RELIABLE);
        enet_host_flush(g_netHost);  // Send immediately instead of waiting for the next enet_host_service.

        sendTick++;

        // We're the host, terminate the match after sending the packet.
        if (TEST_SYNC_KEY(nsyn[myconnectindex].bits, SK_GAMEQUIT) && (myconnectindex == connecthead))
            G_GameExit(" ");
    }
}

void Net_ParsePackets()
{
    if ((g_netMode == NET_OFFLINE) || (g_netHost == NULL))
        return;

    // Send periodic ping data to clients to measure latency.
    Net_SendPing();

    // Pull in packets.
    enet_host_service(g_netHost, NULL, 0);

    if (g_netMode == NET_SERVER)
        Net_ServerGetPackets();
    else if (g_netMode == NET_CLIENT)
        Net_ClientGetPackets();
}

void Net_GetPackets(void)
{
#if 1
    if ((totalclock > quittimer) && (g_gameQuit == 1))
    {
        OSD_Printf("Timeout: Didn't get quit packet in time, exiting.\n");
        G_GameExit(" ");
        return;
    }
#endif

    ChatPipe_Poll();

    if (numplayers < 2 || g_netMode == NET_OFFLINE)
        return;

    Net_ParsePackets();
}

void Net_ClearFIFO(void)
{
    netInput = {};  // Clear all networked input.

    Bmemset(&g_tickData, 0, sizeof(g_tickData));

    Bmemset(&syncError, 0, sizeof(syncError));
    Bmemset(&g_szfirstSyncMsg, 0, sizeof(g_szfirstSyncMsg));
    g_foundSyncError = false;

    bufferjitter = 1;
    mymaxlag = otherminlag = 0;
    gameTick = sendTick = predictTick = 0;

    Net_InitializePrediction();
    Net_ResetLocalSettings();  // Queued settings were meant for ticks that no longer exist.

    for (int32_t i = 0; i < MAXPLAYERS; i++)
    {
        g_player[i].inputTick     = 0;
        g_player[i].minLag        = 0;
        g_player[i].lastSyncTick  = -1;
        g_player[i].lastSpawnTick = 0;
    }
}
