#pragma once

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <Psapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <inttypes.h>
#include <string>
#include <vector>
#include <map>
#include <fstream>

#include "inc/enums.h"
#include "inc/natives.h"
#include "inc/types.h"
#include "inc/main.h"

#include "Utility/General.h"
#include "Utility/Logger.h"
#include "Utility/MathEx.h"
#include "Utility/keymap.h"
#include "Utility/Config.h"

void scriptKeyboardEvent( DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended, BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow );
