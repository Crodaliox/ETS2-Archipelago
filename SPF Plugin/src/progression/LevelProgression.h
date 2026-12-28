#pragma once

#include <SPF_Plugin.h>
#include <SPF_Hooks_API.h>
#include <cstdint>

// Hook for LevelChanged, to intercept the game's update of the player's level.
using LevelChanged_t = void(__fastcall*)(void*, int32_t);

extern LevelChanged_t o_LevelChanged;
extern SPF_Hook_Handle* g_levelChangedHook;

void RegisterLevelChangedHook(const SPF_Core_API* coreAPI);
