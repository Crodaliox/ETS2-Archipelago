#pragma once

#include <SPF_Plugin.h>
#include <SPF_Hooks_API.h>
#include <cstdint>

// Détection des montées de niveau -> LocationChecks.
using LevelChanged_t = void(__fastcall*)(void*, int32_t);

extern LevelChanged_t o_LevelChanged;
extern SPF_Hook_Handle* g_levelChangedHook;

void RegisterLevelChangedHook(const SPF_Core_API* coreAPI);
