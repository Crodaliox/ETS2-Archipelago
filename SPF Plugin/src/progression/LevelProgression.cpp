#include "progression/LevelProgression.h"

#include "archipelago/CheckManager.h"
#include "core/PluginState.h"
#include "progression/SkillHooks.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>

// FUN_1404aed60 (RVA 0x004AED60): called by FUN_1404aecf0 only
// after the game's calculated level differs from the previous level.
// RCX = player context, EDX = newly calculated level.
static constexpr const char* LEVEL_CHANGED_SIGNATURE =
"48 89 5C 24 10 "
"48 89 74 24 18 "
"57 "
"48 83 EC 40 "
"8B F2 "
"48 8B F9 "
"48 8B D1 "
"48 8B 89 B8 07 00 00";

using LevelChanged_t = void(__fastcall*)(void*, int32_t);

LevelChanged_t o_LevelChanged = nullptr;
SPF_Hook_Handle* g_levelChangedHook = nullptr;

// ============================================================
// LEVEL PROGRESSION -> ARCHIPELAGO LOCATION CHECKS
// ============================================================

static void QueueLevelLocationChecks(int32_t reachedLevel)
{
    if (reachedLevel <= 0)
        return;

    const uint64_t configuredCount =
        g_levelLocationCount.load(std::memory_order_relaxed);

    if (configuredCount == 0)
        return;

    const uint64_t targetLevel = (std::min<uint64_t>)(
        static_cast<uint64_t>(reachedLevel),
        configuredCount
        );

    uint64_t firstNewLevel = 0;
    bool saved = true;

    {
        // Lock order matches SavePluginStateLocked and city discovery:
        // progress first, then location queue.
        std::lock_guard<std::mutex> progressLock(g_progressMutex);

        if (targetLevel <= g_highestLevelCheckQueued)
        {
            return;
        }

        firstNewLevel = g_highestLevelCheckQueued + 1;

        {
            std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);

            for (uint64_t level = firstNewLevel; level <= targetLevel; ++level)
            {
                const std::string locationName =
                    "Level Reached: " + std::to_string(level);
                const std::string eventId =
                    "ets2-level-" + std::to_string(level);
                const std::string jsonLine =
                    "{\"type\":\"location_check\","
                    "\"event_id\":\"" + eventId + "\","
                    "\"location_name\":\"" + locationName + "\"}\n";

                g_pendingLocationChecks.push_back({
                    eventId,
                    locationName,
                    jsonLine,
                    std::chrono::steady_clock::now()
                    });
            }
        }

        // The high-water mark and all corresponding pending checks are saved
        // together, so a restart cannot award the same level twice.
        g_highestLevelCheckQueued = targetLevel;
        saved = SavePluginStateLocked();
    }

    for (uint64_t level = firstNewLevel; level <= targetLevel; ++level)
    {
        char buffer[320]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP LEVEL] Level check queued | Level=%llu | Location=Level Reached: %llu | EventID=ets2-level-%llu",
            static_cast<unsigned long long>(level),
            static_cast<unsigned long long>(level),
            static_cast<unsigned long long>(level)
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    if (static_cast<uint64_t>(reachedLevel) > configuredCount)
    {
        char buffer[256]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP LEVEL] Reached level %d exceeds configured Location limit (%llu); checks capped",
            reachedLevel,
            static_cast<unsigned long long>(configuredCount)
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    if (!saved)
    {
        LogMessage(SPF_LOG_ERROR, "[AP LEVEL] Failed to persist level progression checks");
    }
}

// ============================================================
// LEVEL PROGRESSION - LEVEL CHANGE CALLBACK DETOUR
// Target: FUN_1404aed60 (RVA 0x004AED60)
//
// FUN_1404aecf0 calculates the old and new levels and calls this function
// only when they differ. The second argument is the newly calculated level.
// Keep the original game function intact; the detour queues AP level checks.
// ============================================================

static void __fastcall Detour_LevelChanged(
    void* playerContext,
    int32_t newLevel
)
{
    if (!o_LevelChanged)
        return;

    // Preserve all vanilla behavior before updating Archipelago state.
    o_LevelChanged(playerContext, newLevel);

    // Enable skill warnings as soon as ETS2 reports a transition into level 1 or higher.
    if (newLevel >= 1 &&
        g_gameWorldReady.load(std::memory_order_acquire))
    {
        const bool wasAlreadyArmed =
            g_skillBlockWarningArmed.exchange(true, std::memory_order_acq_rel);

        if (!wasAlreadyArmed)
        {
            char buffer[192]{};
            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL BLOCK] Warning armed after in-world level-up | NewLevel=%d",
                newLevel
            );
            LogMessage(SPF_LOG_INFO, buffer);
        }
    }

    QueueLevelLocationChecks(newLevel);
}

void RegisterLevelChangedHook(const SPF_Core_API* coreAPI)
{
    if (g_levelChangedHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[LEVEL HOOK] SPF Hooks API unavailable");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;
    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[LEVEL HOOK] Required hook functions unavailable");
        return;
    }

    const uintptr_t match =
        hooks->Hook_FindPattern(LEVEL_CHANGED_SIGNATURE);

    if (!match)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[LEVEL HOOK] FUN_1404aed60 signature not found"
        );
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart = hooks->Hook_GetFunctionStart(match);
        if (functionStart != match)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[LEVEL HOOK] Signature did not resolve to function start"
            );
            return;
        }
    }

    o_LevelChanged = nullptr;
    g_levelChangedHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "Player_Level_Changed",
        "Progression - Detect Level Changes",
        reinterpret_cast<void*>(&Detour_LevelChanged),
        reinterpret_cast<void**>(&o_LevelChanged),
        LEVEL_CHANGED_SIGNATURE,
        true
    );

    if (g_levelChangedHook && o_LevelChanged)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[LEVEL HOOK] Registered FUN_1404aed60 | Original function preserved | Archipelago level checks enabled"
        );
    }
    else
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[LEVEL HOOK] Registration failed or original function unavailable"
        );
    }
}
