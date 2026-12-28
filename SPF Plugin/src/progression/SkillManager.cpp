#include "progression/SkillManager.h"

#include "core/Platform.h"
#include "core/PluginState.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "utils/Memory.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

// ============================================================
// ARCHIPELAGO - SKILL UPGRADE RECONCILIATION
// ============================================================
// The six objects in group 0 were observed in the skill-screen collection.
// Their current value is at +0x10, their pending value at +0x14, and vtable
// method +0x68 commits pending -> current (FUN_140815480).
//
// The five first objects are numeric skills. The sixth is ADR: its value is a
// bitmask and one AP item unlocks the next low-order option bit.
//
// The desired counters are saved before item_ack. Reconciliation is therefore
// idempotent: if ETS2 memory is changed but the process exits before the next
// plugin save, the same target is safely applied again on the next load.
void ProcessPendingSkillUpgrades()
{
    if (!g_skillRefreshRequested.exchange(false, std::memory_order_acq_rel))
        return;

    static auto nextAttemptAt =
        (std::chrono::steady_clock::time_point::min)();
    const auto now = std::chrono::steady_clock::now();
    const auto scheduleRetry = [&]()
        {
            nextAttemptAt = now + std::chrono::seconds(1);
            g_skillRefreshRequested.store(true, std::memory_order_release);
        };

    if (now < nextAttemptAt)
    {
        g_skillRefreshRequested.store(true, std::memory_order_release);
        return;
    }

    if (!g_gameWorldReady.load(std::memory_order_acquire) ||
        !g_apSlotReady.load(std::memory_order_acquire))
    {
        scheduleRetry();
        return;
    }

    uint32_t targetCounts[6]{};
    uint32_t baseValues[6]{};
    bool baseValuesInitialized = false;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        for (size_t i = 0; i < 6; ++i)
        {
            targetCounts[i] = (std::min)(g_skillUpgradeCounts[i], MAX_SKILL_UPGRADES_PER_CATEGORY);
            baseValues[i] = g_skillBaseValues[i];
        }
        baseValuesInitialized = g_skillBaseValuesInitialized;
    }

    bool hasAnyReward = false;
    for (uint32_t count : targetCounts)
        hasAnyReward = hasAnyReward || count != 0;

    if (!hasAnyReward)
        return;

    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!gameBase)
    {
        scheduleRetry();
        return;
    }

    // Ghidra: DAT_1430ACAA0 with image base 0x140000000.
    constexpr uintptr_t GLOBAL_SKILL_STATE_RVA = 0x030ACAA0;
    constexpr uintptr_t SKILL_GROUP_0_OFFSET = 0x7B8;
    constexpr uintptr_t SKILL_OBJECTS_OFFSET = 0x10;
    constexpr uintptr_t SKILL_OBJECT_STRIDE = 0x18;
    constexpr uintptr_t SKILL_APPLY_VTABLE_OFFSET = 0x68;
    constexpr uintptr_t SKILL_APPLY_FUNCTION_RVA = 0x00815480;
    constexpr uintptr_t REFRESH_SKILL_SNAPSHOT_RVA = 0x004AF020;

    const uintptr_t globalAddress = gameBase + GLOBAL_SKILL_STATE_RVA;
    if (!IsReadableRange(globalAddress, sizeof(uintptr_t)))
    {
        scheduleRetry();
        return;
    }

    const uintptr_t state = *reinterpret_cast<const uintptr_t*>(globalAddress);
    if (!state || !IsReadableRange(state + SKILL_GROUP_0_OFFSET, sizeof(uintptr_t)))
    {
        scheduleRetry();
        return;
    }

    const uintptr_t group = *reinterpret_cast<const uintptr_t*>(state + SKILL_GROUP_0_OFFSET);
    if (!group)
    {
        scheduleRetry();
        return;
    }

    // Capture the profile's initial values once, before the first AP mutation.
    // Persist this baseline first so a crash after a skill write cannot cause
    // the same received item to be added twice on the next launch.
    if (!baseValuesInitialized)
    {
        uint32_t capturedBaseValues[6]{};
        for (size_t skillIndex = 0; skillIndex < 6; ++skillIndex)
        {
            const uintptr_t object =
                group + SKILL_OBJECTS_OFFSET + (skillIndex * SKILL_OBJECT_STRIDE);
            if (!IsReadableRange(object, 0x18))
            {
                scheduleRetry();
                return;
            }
            capturedBaseValues[skillIndex] =
                *reinterpret_cast<const uint32_t*>(object + 0x10);
        }

        bool baselineSaved = true;
        {
            std::lock_guard<std::mutex> lock(g_progressMutex);
            if (!g_skillBaseValuesInitialized)
            {
                for (size_t i = 0; i < 6; ++i)
                    g_skillBaseValues[i] = capturedBaseValues[i];
                g_skillBaseValuesInitialized = true;
                baselineSaved = SavePluginStateLocked();
                if (!baselineSaved)
                {
                    g_skillBaseValuesInitialized = false;
                    for (size_t i = 0; i < 6; ++i)
                        g_skillBaseValues[i] = 0;
                }
            }

            for (size_t i = 0; i < 6; ++i)
                baseValues[i] = g_skillBaseValues[i];
            baseValuesInitialized = g_skillBaseValuesInitialized;
        }

        if (!baselineSaved || !baseValuesInitialized)
        {
            LogMessage(SPF_LOG_ERROR, "[AP SKILL] Could not persist initial skill baseline; retrying");
            scheduleRetry();
            return;
        }

        LogMessage(SPF_LOG_INFO, "[AP SKILL] Initial profile skill values captured for additive AP upgrades");
    }

    const uintptr_t expectedApplyAddress = gameBase + SKILL_APPLY_FUNCTION_RVA;
    static constexpr const char* SKILL_DISPLAY_NAMES[] = {
        "Long Distance",
        "High Value Cargo",
        "Fragile Cargo",
        "Just-in-Time Delivery",
        "Eco Driving",
        "ADR"
    };

    bool changedAny = false;
    bool retryNeeded = false;

    for (size_t skillIndex = 0; skillIndex < 6; ++skillIndex)
    {
        const uint32_t desiredCount = targetCounts[skillIndex];
        if (desiredCount == 0)
            continue;

        const uintptr_t object =
            group + SKILL_OBJECTS_OFFSET + (skillIndex * SKILL_OBJECT_STRIDE);

        if (!IsReadableRange(object, 0x18))
        {
            retryNeeded = true;
            continue;
        }

        const uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
        if (!vtable || !IsReadableRange(vtable + SKILL_APPLY_VTABLE_OFFSET, sizeof(uintptr_t)))
        {
            retryNeeded = true;
            continue;
        }

        const uintptr_t applyAddress =
            *reinterpret_cast<const uintptr_t*>(vtable + SKILL_APPLY_VTABLE_OFFSET);

        // Refuse to call an unexpected vtable target. This confirms that the
        // plugin is still looking at the function identified in the current
        // Ghidra analysis instead of an unrelated method after a game update.
        if (applyAddress != expectedApplyAddress || !IsExecutableAddress(applyAddress))
        {
            retryNeeded = true;
            continue;
        }

        uint32_t currentValue = *reinterpret_cast<const uint32_t*>(object + 0x10);
        uint32_t desiredValue = desiredCount;

        if (skillIndex == 5)
        {
            // ADR is a six-option bitmask. Starting from the captured profile
            // mask, each AP item unlocks the next still-locked option.
            desiredValue = baseValues[skillIndex];
            uint32_t remainingUnlocks = desiredCount;
            for (uint32_t bit = 0; bit < 6 && remainingUnlocks > 0; ++bit)
            {
                const uint32_t bitMask = 1u << bit;
                if ((desiredValue & bitMask) == 0)
                {
                    desiredValue |= bitMask;
                    --remainingUnlocks;
                }
            }

            // Preserve any additional flags already enabled in the live profile.
            desiredValue |= currentValue;
        }
        else
        {
            // Numeric skill rewards are additive to the saved profile baseline.
            desiredValue = (std::min)(6u, baseValues[skillIndex] + desiredCount);
            if (static_cast<int32_t>(currentValue) >= static_cast<int32_t>(desiredValue))
            {
                // Never reduce an existing vanilla skill level.
                continue;
            }
        }

        if (currentValue == desiredValue)
            continue;

        // FUN_140815480: *(int*)(skill + 0x10) = *(int*)(skill + 0x14).
        *reinterpret_cast<uint32_t*>(object + 0x14) = desiredValue;
        using ApplySkillValue_t = void(__fastcall*)(void*);
        const auto applySkillValue = reinterpret_cast<ApplySkillValue_t>(applyAddress);
        applySkillValue(reinterpret_cast<void*>(object));

        const uint32_t appliedValue = *reinterpret_cast<const uint32_t*>(object + 0x10);
        if (appliedValue != desiredValue)
        {
            char warning[256]{};
            std::snprintf(
                warning,
                sizeof(warning),
                "[AP SKILL] Apply did not reach target | Skill=%s | Expected=0x%08X | Actual=0x%08X",
                SKILL_DISPLAY_NAMES[skillIndex],
                desiredValue,
                appliedValue
            );
            LogMessage(SPF_LOG_WARN, warning);
            retryNeeded = true;
            continue;
        }

        changedAny = true;
        char logBuffer[256]{};
        if (skillIndex == 5)
        {
            std::snprintf(
                logBuffer,
                sizeof(logBuffer),
                "[AP SKILL] ADR options updated | Unlocked=%u/6 | Mask=0x%02X",
                desiredCount,
                appliedValue & 0x3Fu
            );
        }
        else
        {
            std::snprintf(
                logBuffer,
                sizeof(logBuffer),
                "[AP SKILL] Skill level updated | Skill=%s | Level=%u/6",
                SKILL_DISPLAY_NAMES[skillIndex],
                appliedValue
            );
        }
        LogMessage(SPF_LOG_INFO, logBuffer);
    }

    if (changedAny)
    {
        // FUN_1404AF020 refreshes the game's cached skill values from the two
        // global skill groups. It is called by ETS2 after the vanilla Apply UI.
        const uintptr_t refreshAddress = gameBase + REFRESH_SKILL_SNAPSHOT_RVA;
        static constexpr unsigned char REFRESH_PROLOGUE[] = { 0x48, 0x89, 0x5C, 0x24, 0x08 };

        if (IsExecutableAddress(refreshAddress) &&
            IsReadableRange(refreshAddress, sizeof(REFRESH_PROLOGUE)) &&
            std::memcmp(
                reinterpret_cast<const void*>(refreshAddress),
                REFRESH_PROLOGUE,
                sizeof(REFRESH_PROLOGUE)
            ) == 0)
        {
            using RefreshSkillSnapshot_t = void(__fastcall*)(void*);
            const auto refreshSkillSnapshot =
                reinterpret_cast<RefreshSkillSnapshot_t>(refreshAddress);
            refreshSkillSnapshot(reinterpret_cast<void*>(state));
            LogMessage(SPF_LOG_INFO, "[AP SKILL] ETS2 skill snapshot refreshed");
        }
        else
        {
            LogMessage(
                SPF_LOG_WARN,
                "[AP SKILL] Skill values were committed, but FUN_1404AF020 did not pass its address/prologue check"
            );
        }
    }

    if (retryNeeded)
        scheduleRetry();
}
