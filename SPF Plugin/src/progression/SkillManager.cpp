#include "progression/SkillManager.h"

#include "core/Platform.h"
#include "core/PluginState.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "utils/Memory.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace
{
    constexpr size_t SKILL_COUNT = 6;
    constexpr uintptr_t GLOBAL_SKILL_STATE_RVA = 0x030ACAA0;
    constexpr uintptr_t SKILL_GROUP_0_OFFSET = 0x7B8;
    constexpr uintptr_t SKILL_OBJECTS_OFFSET = 0x10;
    constexpr uintptr_t SKILL_OBJECT_STRIDE = 0x18;

    constexpr const char* SKILL_NAMES[SKILL_COUNT] = {
        "Long Distance",
        "High Value Cargo",
        "Fragile Cargo",
        "Just-in-Time Delivery",
        "Eco Driving",
        "ADR"
    };

    bool IsWritableRange(uintptr_t address, size_t size)
    {
        if (address == 0 || size == 0)
            return false;

        const uintptr_t maxAddress = (std::numeric_limits<uintptr_t>::max)();
        if (address > maxAddress - size)
            return false;

        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) != sizeof(info))
            return false;

        if (info.State != MEM_COMMIT ||
            (info.Protect & PAGE_GUARD) != 0 ||
            (info.Protect & 0xFF) == PAGE_NOACCESS)
        {
            return false;
        }

        const DWORD protection = info.Protect & 0xFF;
        const bool writable =
            protection == PAGE_READWRITE ||
            protection == PAGE_WRITECOPY ||
            protection == PAGE_EXECUTE_READWRITE ||
            protection == PAGE_EXECUTE_WRITECOPY;

        if (!writable)
            return false;

        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
        if (regionBase > maxAddress - info.RegionSize)
            return false;

        const uintptr_t regionEnd = regionBase + info.RegionSize;
        return address >= regionBase && address + size <= regionEnd;
    }
}

void ProcessPendingSkillUpgrades()
{
    if (!g_skillRefreshRequested.exchange(false, std::memory_order_acq_rel))
        return;

    static auto nextAttemptAt = (std::chrono::steady_clock::time_point::min)();
    static bool retryWarningLogged = false;

    const auto now = std::chrono::steady_clock::now();
    const auto scheduleRetry = [&](const char* warning)
        {
            if (warning && !retryWarningLogged)
            {
                LogMessage(SPF_LOG_WARN, warning);
                retryWarningLogged = true;
            }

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
        scheduleRetry(nullptr);
        return;
    }

    uint32_t targetCounts[SKILL_COUNT]{};
    uint32_t baseValues[SKILL_COUNT]{};
    bool baseValuesInitialized = false;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        for (size_t i = 0; i < SKILL_COUNT; ++i)
        {
            targetCounts[i] = (std::min)(
                g_skillUpgradeCounts[i],
                MAX_SKILL_UPGRADES_PER_CATEGORY
                );
            baseValues[i] = g_skillBaseValues[i];
        }
        baseValuesInitialized = g_skillBaseValuesInitialized;
    }

    bool hasAnyReward = false;
    for (const uint32_t count : targetCounts)
        hasAnyReward = hasAnyReward || count != 0;

    if (!hasAnyReward)
    {
        retryWarningLogged = false;
        return;
    }

    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (gameBase == 0)
    {
        scheduleRetry("[AP SKILL] Could not locate the ETS2 module; retrying.");
        return;
    }

    const uintptr_t globalAddress = gameBase + GLOBAL_SKILL_STATE_RVA;
    if (!IsReadableRange(globalAddress, sizeof(uintptr_t)))
    {
        scheduleRetry("[AP SKILL] Skill state is not available; retrying.");
        return;
    }

    const uintptr_t state = *reinterpret_cast<const uintptr_t*>(globalAddress);
    if (state == 0 ||
        state > (std::numeric_limits<uintptr_t>::max)() - SKILL_GROUP_0_OFFSET ||
        !IsReadableRange(state + SKILL_GROUP_0_OFFSET, sizeof(uintptr_t)))
    {
        scheduleRetry("[AP SKILL] Skill state is not available; retrying.");
        return;
    }

    const uintptr_t group =
        *reinterpret_cast<const uintptr_t*>(state + SKILL_GROUP_0_OFFSET);
    if (group == 0 ||
        group > (std::numeric_limits<uintptr_t>::max)() -
        (SKILL_OBJECTS_OFFSET + ((SKILL_COUNT - 1) * SKILL_OBJECT_STRIDE) + 0x18))
    {
        scheduleRetry("[AP SKILL] Skill objects are not available; retrying.");
        return;
    }

    if (!baseValuesInitialized)
    {
        uint32_t capturedBaseValues[SKILL_COUNT]{};

        for (size_t skillIndex = 0; skillIndex < SKILL_COUNT; ++skillIndex)
        {
            const uintptr_t object =
                group + SKILL_OBJECTS_OFFSET + (skillIndex * SKILL_OBJECT_STRIDE);

            if (!IsReadableRange(object, 0x18))
            {
                scheduleRetry("[AP SKILL] Could not read the initial skill values; retrying.");
                return;
            }

            capturedBaseValues[skillIndex] =
                *reinterpret_cast<const uint32_t*>(object + 0x10);
        }

        // The Long Distance rank used during the initial in-game validation may
        // already be included in the profile. Do not grant that test reward twice.
        if (targetCounts[0] != 0)
        {
            if (capturedBaseValues[0] > 0)
                --capturedBaseValues[0];
        }

        bool baselineSaved = true;
        {
            std::lock_guard<std::mutex> lock(g_progressMutex);

            if (!g_skillBaseValuesInitialized)
            {
                for (size_t i = 0; i < SKILL_COUNT; ++i)
                    g_skillBaseValues[i] = capturedBaseValues[i];

                g_skillBaseValuesInitialized = true;
                baselineSaved = SavePluginStateLocked();

                if (!baselineSaved)
                {
                    g_skillBaseValuesInitialized = false;
                    for (size_t i = 0; i < SKILL_COUNT; ++i)
                        g_skillBaseValues[i] = 0;
                }
            }

            for (size_t i = 0; i < SKILL_COUNT; ++i)
                baseValues[i] = g_skillBaseValues[i];
            baseValuesInitialized = g_skillBaseValuesInitialized;
        }

        if (!baselineSaved || !baseValuesInitialized)
        {
            scheduleRetry("[AP SKILL] Could not save the initial skill values; retrying.");
            return;
        }
    }

    bool retryNeeded = false;
    bool wroteAny = false;

    for (size_t skillIndex = 0; skillIndex < SKILL_COUNT; ++skillIndex)
    {
        const uint32_t itemCount = targetCounts[skillIndex];
        if (itemCount == 0)
            continue;

        const uintptr_t object =
            group + SKILL_OBJECTS_OFFSET + (skillIndex * SKILL_OBJECT_STRIDE);

        if (!IsReadableRange(object, 0x18))
        {
            retryNeeded = true;
            continue;
        }

        const uint32_t currentValue =
            *reinterpret_cast<const uint32_t*>(object + 0x10);
        const uint32_t pendingValue =
            *reinterpret_cast<const uint32_t*>(object + 0x14);

        uint32_t desiredValue = 0;

        if (skillIndex == 5)
        {
            desiredValue = baseValues[skillIndex];
            uint32_t remainingUnlocks = itemCount;

            for (uint32_t bit = 0; bit < 6 && remainingUnlocks > 0; ++bit)
            {
                const uint32_t bitMask = 1u << bit;
                if ((desiredValue & bitMask) == 0)
                {
                    desiredValue |= bitMask;
                    --remainingUnlocks;
                }
            }

            desiredValue |= currentValue;
            desiredValue |= pendingValue;
        }
        else
        {
            desiredValue = (std::min)(
                6u,
                baseValues[skillIndex] + itemCount
                );

            if (currentValue >= desiredValue || pendingValue > desiredValue)
                continue;
        }

        if (pendingValue == desiredValue)
            continue;

        const uintptr_t pendingAddress = object + 0x14;
        if (!IsWritableRange(pendingAddress, sizeof(uint32_t)))
        {
            retryNeeded = true;
            continue;
        }

        *reinterpret_cast<volatile uint32_t*>(pendingAddress) = desiredValue;
        MemoryBarrier();

        const uint32_t currentAfter =
            *reinterpret_cast<const volatile uint32_t*>(object + 0x10);
        const uint32_t pendingAfter =
            *reinterpret_cast<const volatile uint32_t*>(object + 0x14);

        if (pendingAfter != desiredValue || currentAfter != currentValue)
        {
            retryNeeded = true;
            continue;
        }

        wroteAny = true;
    }

    if (wroteAny)
        LogMessage(SPF_LOG_INFO, "[AP SKILL] Skill upgrades prepared in the ETS2 skill screen.");

    if (retryNeeded)
        scheduleRetry("[AP SKILL] Some skill upgrades could not be prepared; retrying.");
    else
        retryWarningLogged = false;
}
