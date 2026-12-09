//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Browser build glue (Emscripten only): the page's touch controls feed the
// local player's input like a joystick, its buttons queue console commands,
// and web_status() tells it who is in view and what that bot is doing.

#ifndef WEB_H
#define WEB_H

#ifdef __EMSCRIPTEN__
#include "control.h"

void Web_AddInput(ControlInfo *info);  // P_GetInput, after CONTROL_GetInput.
void Web_Frame(void);                  // Main loop, once per frame.
#endif

#endif
