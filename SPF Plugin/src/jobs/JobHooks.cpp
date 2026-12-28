#include "jobs/JobHooks.h"

#include "core/PluginState.h"
#include "jobs/QuickJobManager.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "utils/Memory.h"
#include <cstdio>

static constexpr const char* QUICK_JOBS_ROW_SIGNATURE =
"48 89 74 24 10 57 "
"48 81 EC 60 08 00 00 "
"4C 8D 54 24 58 "
"48 8B F2";

QuickJobsRowUpdate_t o_QuickJobsRowUpdate = nullptr;
SPF_Hook_Handle* g_quickJobsRowHook = nullptr;

// ============================================================
// QUICK JOBS - ROW UPDATE DETOUR
//
// Hook positionné sur FUN_140fc3a90.
//
// Objectif :
// - Lire le nombre réel d'entrées disponibles.
// - Appliquer temporairement la limite calculée.
// - Appeler la fonction originale.
// - Restaurer le compteur original.
// ============================================================

static void Detour_QuickJobsRowUpdate(
    void* param1,
    uint64_t param2
)
{
    if (!o_QuickJobsRowUpdate)
        return;

    if (!param1)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    const SPF_Hooks_API* hooks =
        g_coreAPI ? g_coreAPI->hooks : nullptr;

    const uintptr_t base = reinterpret_cast<uintptr_t>(param1);

    // Compteur d'entrées : param1 + 0x2B0.
    const uintptr_t countAddress = base + 0x2B0;

    int64_t originalCount = -1;

    if (!ReadMemoryInt64(hooks, countAddress, originalCount))
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Vérification de cohérence.
    if (originalCount < 0 || originalCount > MAX_QUICK_JOBS)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Récupération de la limite dynamique.
    int64_t requestedLimit = g_quickJobsDisplayLimit.load();

    if (requestedLimit < 0)
        requestedLimit = 0;

    if (requestedLimit > MAX_QUICK_JOBS)
        requestedLimit = MAX_QUICK_JOBS;

    // Ne jamais afficher plus d'offres que celles générées par le jeu.
    const int64_t effectiveCount =
        (originalCount < requestedLimit) ? originalCount : requestedLimit;

    // Aucune modification nécessaire.
    if (effectiveCount >= originalCount)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    auto* countPointer =
        reinterpret_cast<volatile int64_t*>(countAddress);

    // Application temporaire de la limite.
    *countPointer = effectiveCount;

    // Appel de la fonction originale.
    o_QuickJobsRowUpdate(param1, param2);

    // Restauration du compteur original.
    *countPointer = originalCount;

    char buffer[320];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ ROW] index=%llu | originalCount=%lld | "
        "displayLimit=%lld | effectiveCount=%lld | restored",
        static_cast<unsigned long long>(param2),
        static_cast<long long>(originalCount),
        static_cast<long long>(requestedLimit),
        static_cast<long long>(effectiveCount)
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// ============================================================
// QUICK JOBS - HOOK REGISTRATION
// ============================================================

void RegisterQuickJobsRowHook(const SPF_Core_API* coreAPI)
{
    if (g_quickJobsRowHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Hooks API unavailable");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Missing API functions");
        return;
    }

    const uintptr_t match = hooks->Hook_FindPattern(QUICK_JOBS_ROW_SIGNATURE);

    if (match == 0)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Signature not found");
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart = hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Invalid function start");
            return;
        }
    }

    g_quickJobsRowHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "QuickJobs_RowUpdate",
        "Quick Jobs - Row Update",
        reinterpret_cast<void*>(&Detour_QuickJobsRowUpdate),
        reinterpret_cast<void**>(&o_QuickJobsRowUpdate),
        QUICK_JOBS_ROW_SIGNATURE,
        true
    );

    LogMessage(
        SPF_LOG_INFO,
        g_quickJobsRowHook
        ? "[QJ ROW HOOK] Registration successful"
        : "[QJ ROW HOOK] Registration failed"
    );
}
