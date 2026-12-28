#pragma once

#include <SPF_Plugin.h>
#include <SPF_Hooks_API.h>
#include <cstdint>

// Hook d'affichage des offres Quick Jobs.
using QuickJobsRowUpdate_t = void(*)(void*, uint64_t);

extern QuickJobsRowUpdate_t o_QuickJobsRowUpdate;
extern SPF_Hook_Handle* g_quickJobsRowHook;

void RegisterQuickJobsRowHook(const SPF_Core_API* coreAPI);
