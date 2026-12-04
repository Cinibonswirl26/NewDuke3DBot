//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Nav graph cache. The slow part of the build (sampling and link tests) is
// saved per map in botnav/<map>.nav and loaded the next time the same map is
// built. The file is keyed by a hash of everything the build reads (sectors,
// walls, sprites, effector state, tile sizes, physics constants) and of the
// game binary's contents, so a hit gives exactly what a fresh build would. Any change
// means a miss and a fresh build; a miss is always safe. The cache only
// changes how fast the graph is made, never what it is, so peers with and
// without a cache stay in sync.

#pragma once

#include "compat.h"

extern int32_t bot_nav_cache;  // 0: always build and never write the cache.

uint64_t BotNavCache_Key(void);           // Call before the build touches the world.
bool     BotNavCache_Load(uint64_t key);  // Fills nodes, links and the per-sector node index.
void     BotNavCache_Save(uint64_t key);
void     BotNavCache_RegisterCommands(void);
