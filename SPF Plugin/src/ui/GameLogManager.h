#pragma once

#include <SPF_Plugin.h>
#include <SPF_GameLog_API.h>

// Shared state for game log callbacks. Access must be synchronized with g_gameLogMutex.
extern const SPF_GameLog_API* g_gameLogAPI;
extern SPF_GameLog_Handle* g_gameLogContext;
extern SPF_GameLog_Callback_Handle* g_gameLogSubscription;

void RegisterQuickJobSelectionLogCallback(const SPF_Core_API* coreAPI);
