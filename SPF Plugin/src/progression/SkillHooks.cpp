#include "progression/SkillHooks.h"

#include "ui/NotificationManager.h"
#include "utils/Logger.h"
#include "utils/Memory.h"
#include "core/Platform.h"
#include <cstdio>
#include <intrin.h>

static constexpr const char* SKILLS_APPLY_REQUEST_SIGNATURE =
"40 55 53 56 57 41 56 "
"48 8D 6C 24 C9 "
"48 81 EC D0 00 00 00 "
"48 8B D9 84 D2";

using SkillsApplyRequest_t = void(__fastcall*)(void*, char);

static constexpr const char* SKILL_NUMERIC_CHANGE_SIGNATURE =
"48 89 5C 24 08 "
"48 89 74 24 10 "
"57 "
"48 83 EC 20 "
"48 8B 01 "
"48 8B F2 "
"8B 12 "
"41 8B D8 "
"48 8B F9 "
"FF 50 50";

static constexpr const char* SKILL_FLAG_TOGGLE_SIGNATURE =
"48 89 5C 24 08 "
"48 89 74 24 10 "
"57 "
"48 83 EC 20 "
"48 8B 01 "
"48 8B F2 "
"8B 12 "
"41 8B F8 "
"48 8B D9 "
"FF 50 50";

SkillsApplyRequest_t o_SkillsApplyRequest = nullptr;
SPF_Hook_Handle* g_skillsApplyRequestHook = nullptr;

// FUN_1408153B0 returns its success/failure flag in AL. The third
// argument is read from R8D and represents the requested numeric level.
using SkillNumericChange_t =
uint8_t(__fastcall*)(void*, int32_t*, int32_t);

// FUN_140815650 returns its success/failure flag in AL. The third
// argument is the ADR/flag option index.
using SkillFlagToggle_t =
uint8_t(__fastcall*)(void*, int32_t*, uint32_t);

SkillNumericChange_t o_SkillNumericChange = nullptr;
SkillFlagToggle_t o_SkillFlagToggle = nullptr;

SPF_Hook_Handle* g_skillNumericChangeHook = nullptr;
SPF_Hook_Handle* g_skillFlagToggleHook = nullptr;

std::atomic<bool> g_skillBlockWarningArmed{ false };
std::atomic<int64_t> g_lastSkillBlockWarningAtMs{ 0 };

using GetSkillCollection_t = void* (__fastcall*)(void*);

static void TraceSkillApplyTargets(void* skillScreen)
{
    if (!skillScreen)
        return;

    // FUN_14111b530 récupère son fournisseur de compétences à +0x1B8.
    uintptr_t provider = *reinterpret_cast<uintptr_t*>(
        reinterpret_cast<uintptr_t>(skillScreen) + 0x1B8
        );

    if (!provider)
        return;

    // Récupération de la vtable du fournisseur.
    uintptr_t providerVtable =
        *reinterpret_cast<uintptr_t*>(provider);

    if (!providerVtable)
        return;

    // Fonction virtuelle située à l'offset +0x08.
    auto getCollection =
        *reinterpret_cast<GetSkillCollection_t*>(
            providerVtable + 0x08
            );

    if (!getCollection)
        return;

    // Récupération de la collection des compétences.
    void* collection = getCollection(
        reinterpret_cast<void*>(provider)
    );

    if (!collection)
        return;

    uintptr_t collectionAddress =
        reinterpret_cast<uintptr_t>(collection);

    // D'après le désassemblage :
    // collection + 0x08 = tableau des objets
    // collection + 0x10 = nombre d'éléments
    auto** items = *reinterpret_cast<void***>(
        collectionAddress + 0x08
        );

    uint64_t count = *reinterpret_cast<uint64_t*>(
        collectionAddress + 0x10
        );

    if (!items || count > 128)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[SKILL TRACE] Invalid collection"
        );
        return;
    }

    uintptr_t gameBase =
        reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));

    char buffer[512]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL TRACE] Collection found | Count=%llu",
        static_cast<unsigned long long>(count)
    );

    LogMessage(SPF_LOG_INFO, buffer);

    for (uint64_t i = 0; i < count; ++i)
    {
        if (!items[i])
            continue;

        // Vtable de l'objet compétence.
        uintptr_t skillVtable =
            *reinterpret_cast<uintptr_t*>(items[i]);

        if (!skillVtable)
            continue;

        // Fonction virtuelle à l'offset +0x68.
        uintptr_t target =
            *reinterpret_cast<uintptr_t*>(skillVtable + 0x68);

        uintptr_t ghidraAddress = 0;

        if (target >= gameBase)
        {
            ghidraAddress =
                0x140000000ULL + (target - gameBase);
        }

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL TRACE] Item=%llu | Object=%p | VTable=0x%llX | Target=0x%llX | Ghidra=0x%llX",
            static_cast<unsigned long long>(i),
            items[i],
            static_cast<unsigned long long>(skillVtable),
            static_cast<unsigned long long>(target),
            static_cast<unsigned long long>(ghidraAddress)
        );

        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void TraceSkillStateGetters()
{
    const uintptr_t gameBase =
        reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));

    // DAT_1430acaa0 - base Ghidra 0x140000000
    constexpr uintptr_t GLOBAL_SKILL_STATE_RVA = 0x030ACAA0;

    const uintptr_t globalAddress =
        gameBase + GLOBAL_SKILL_STATE_RVA;

    if (!IsReadableRange(globalAddress, sizeof(uintptr_t)))
    {
        LogMessage(SPF_LOG_WARN,
            "[SKILL GETTERS] Global address is not readable");
        return;
    }

    const uintptr_t state =
        *reinterpret_cast<const uintptr_t*>(globalAddress);

    if (!state)
    {
        LogMessage(SPF_LOG_WARN,
            "[SKILL GETTERS] Global state is null");
        return;
    }

    char buffer[512]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL GETTERS] State=%p",
        reinterpret_cast<void*>(state));

    LogMessage(SPF_LOG_INFO, buffer);

    // Les deux ensembles sont situés dans la structure principale.
    const uintptr_t groupOffsets[] = { 0x7B8, 0x7C0 };

    for (int groupIndex = 0; groupIndex < 2; ++groupIndex)
    {
        const uintptr_t groupPointerAddress =
            state + groupOffsets[groupIndex];

        if (!IsReadableRange(
            groupPointerAddress, sizeof(uintptr_t)))
        {
            continue;
        }

        const uintptr_t group =
            *reinterpret_cast<const uintptr_t*>(groupPointerAddress);

        if (!group)
            continue;

        for (int i = 0; i < 6; ++i)
        {
            // Les six objets sont espacés de 0x18 octets.
            const uintptr_t object =
                group + 0x10 + (i * 0x18);

            if (!IsReadableRange(object, sizeof(uintptr_t)))
                continue;

            const uintptr_t vtable =
                *reinterpret_cast<const uintptr_t*>(object);

            if (!vtable ||
                !IsReadableRange(vtable + 0x10, sizeof(uintptr_t)))
            {
                continue;
            }

            // Méthode virtuelle à l'offset +0x10.
            const uintptr_t getter =
                *reinterpret_cast<const uintptr_t*>(vtable + 0x10);

            uintptr_t ghidraAddress = 0;

            if (getter >= gameBase)
            {
                ghidraAddress =
                    0x140000000ULL + (getter - gameBase);
            }

            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL GETTERS] Group=%d | Item=%d | Object=0x%llX | VTable=0x%llX | Getter=0x%llX | Ghidra=0x%llX",
                groupIndex,
                i,
                static_cast<unsigned long long>(object),
                static_cast<unsigned long long>(vtable),
                static_cast<unsigned long long>(getter),
                static_cast<unsigned long long>(ghidraAddress)
            );

            LogMessage(SPF_LOG_INFO, buffer);
        }
    }
}

// ============================================================
// SKILLS - APPLY REQUEST HOOK (OBSERVATION ONLY)
// Target: FUN_14111b530
// RVA: 0x0111B530
// ============================================================

static void __fastcall Detour_SkillsApplyRequest(
    void* skillScreen,
    char requestConfirmation)
{
    static std::atomic<uint64_t> callCount{ 0 };

    const uint64_t currentCall =
        callCount.fetch_add(1, std::memory_order_relaxed) + 1;

    char buffer[256]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL HOOK] FUN_14111b530 called | Call=%llu | this=%p | param2=%d",
        static_cast<unsigned long long>(currentCall),
        skillScreen,
        static_cast<int>(requestConfirmation)
    );

    LogMessage(SPF_LOG_INFO, buffer);

    // Diagnostic uniquement lors de la validation.
    if (requestConfirmation == 0)
    {
        TraceSkillApplyTargets(skillScreen);
        TraceSkillStateGetters();
    }

    if (o_SkillsApplyRequest)
        o_SkillsApplyRequest(skillScreen, requestConfirmation);
}

// ============================================================
// SKILLS - VANILLA ALLOCATION BLOCKING
//
// FUN_1408153B0: numeric skill progression.
// FUN_140815650: ADR / bit-flag skill progression.
//
// Both functions return a success flag in AL. Returning 0 without
// calling the original function rejects the requested change before
// either the pending skill value or available skill points are changed.
// ============================================================

static __declspec(noinline) uint8_t __fastcall Detour_SkillNumericChange(
    void* skill,
    int32_t* availablePoints,
    int32_t requestedLevel)
{
    const uintptr_t callerAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
    QueueSkillBlockWarningIfEligible("numeric", callerAddress);

    static std::atomic<uint64_t> callCount{ 0 };
    const uint64_t call =
        callCount.fetch_add(1, std::memory_order_relaxed) + 1;

    if (call <= 30)
    {
        const uintptr_t gameBase = reinterpret_cast<uintptr_t>(
            GetModuleHandleW(nullptr)
            );
        const uintptr_t callerRva =
            callerAddress >= gameBase ? callerAddress - gameBase : 0;

        char buffer[384]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL BLOCK] Numeric allocation denied | Call=%llu | CallerRVA=0x%llX | Object=%p | PointsPtr=%p | RequestedLevel=%d",
            static_cast<unsigned long long>(call),
            static_cast<unsigned long long>(callerRva),
            skill,
            availablePoints,
            requestedLevel
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    // Deliberately do not call o_SkillNumericChange.
    // The original function writes skill +0x14 and subtracts from *availablePoints.
    return 0;
}

static __declspec(noinline) uint8_t __fastcall Detour_SkillFlagToggle(
    void* skill,
    int32_t* availablePoints,
    uint32_t optionIndex)
{
    const uintptr_t callerAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
    QueueSkillBlockWarningIfEligible("flag", callerAddress);

    static std::atomic<uint64_t> callCount{ 0 };
    const uint64_t call =
        callCount.fetch_add(1, std::memory_order_relaxed) + 1;

    if (call <= 30)
    {
        const uintptr_t gameBase = reinterpret_cast<uintptr_t>(
            GetModuleHandleW(nullptr)
            );
        const uintptr_t callerRva =
            callerAddress >= gameBase ? callerAddress - gameBase : 0;

        char buffer[384]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL BLOCK] Flag allocation denied | Call=%llu | CallerRVA=0x%llX | Object=%p | PointsPtr=%p | Option=%u",
            static_cast<unsigned long long>(call),
            static_cast<unsigned long long>(callerRva),
            skill,
            availablePoints,
            optionIndex
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    // Deliberately do not call o_SkillFlagToggle.
    // The original function changes the pending bitmask and skill-point counter.
    return 0;
}

static bool IsSkillHookTargetValid(
    const SPF_Hooks_API* hooks,
    uintptr_t match,
    const char* hookLabel)
{
    if (!match)
    {
        char buffer[192]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL BLOCK] %s signature not found",
            hookLabel
        );
        LogMessage(SPF_LOG_ERROR, buffer);
        return false;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart =
            hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            char buffer[224]{};
            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL BLOCK] %s signature did not resolve to function start",
                hookLabel
            );
            LogMessage(SPF_LOG_ERROR, buffer);
            return false;
        }
    }

    return true;
}

void RegisterSkillMutationHooks(const SPF_Core_API* coreAPI)
{
    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL BLOCK] SPF Hooks API unavailable"
        );
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;
    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL BLOCK] Required SPF hook functions unavailable"
        );
        return;
    }

    // ========================================================
    // NUMERIC SKILLS: FUN_1408153B0 (RVA 0x008153B0)
    // ========================================================

    if (!g_skillNumericChangeHook)
    {
        const uintptr_t match =
            hooks->Hook_FindPattern(SKILL_NUMERIC_CHANGE_SIGNATURE);

        if (IsSkillHookTargetValid(hooks, match, "Numeric skill"))
        {
            o_SkillNumericChange = nullptr;
            g_skillNumericChangeHook = hooks->Hook_Register(
                PLUGIN_NAME,
                "Skill_Numeric_Change",
                "Skills - Block Vanilla Numeric Allocation",
                reinterpret_cast<void*>(&Detour_SkillNumericChange),
                reinterpret_cast<void**>(&o_SkillNumericChange),
                SKILL_NUMERIC_CHANGE_SIGNATURE,
                true
            );

            if (g_skillNumericChangeHook)
            {
                LogMessage(
                    SPF_LOG_INFO,
                    "[SKILL BLOCK] Numeric skill hook registered | Vanilla allocation blocked"
                );
            }
            else
            {
                LogMessage(
                    SPF_LOG_ERROR,
                    "[SKILL BLOCK] Numeric skill hook registration failed"
                );
            }
        }
    }
    else
    {
        LogMessage(
            SPF_LOG_INFO,
            "[SKILL BLOCK] Numeric skill hook already registered"
        );
    }

    // ========================================================
    // ADR / FLAG SKILLS: FUN_140815650 (RVA 0x00815650)
    // ========================================================

    if (!g_skillFlagToggleHook)
    {
        const uintptr_t match =
            hooks->Hook_FindPattern(SKILL_FLAG_TOGGLE_SIGNATURE);

        if (IsSkillHookTargetValid(hooks, match, "Flag skill"))
        {
            o_SkillFlagToggle = nullptr;
            g_skillFlagToggleHook = hooks->Hook_Register(
                PLUGIN_NAME,
                "Skill_Flag_Toggle",
                "Skills - Block Vanilla Flag Allocation",
                reinterpret_cast<void*>(&Detour_SkillFlagToggle),
                reinterpret_cast<void**>(&o_SkillFlagToggle),
                SKILL_FLAG_TOGGLE_SIGNATURE,
                true
            );

            if (g_skillFlagToggleHook)
            {
                LogMessage(
                    SPF_LOG_INFO,
                    "[SKILL BLOCK] Flag skill hook registered | Vanilla allocation blocked"
                );
            }
            else
            {
                LogMessage(
                    SPF_LOG_ERROR,
                    "[SKILL BLOCK] Flag skill hook registration failed"
                );
            }
        }
    }
    else
    {
        LogMessage(
            SPF_LOG_INFO,
            "[SKILL BLOCK] Flag skill hook already registered"
        );
    }
}

void RegisterSkillsApplyRequestHook(
    const SPF_Core_API* coreAPI
)
{
    if (g_skillsApplyRequestHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] SPF Hooks API unavailable"
        );
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] Required hook functions unavailable"
        );
        return;
    }

    // Vérifier que la signature correspond au début d'une fonction.
    const uintptr_t match =
        hooks->Hook_FindPattern(SKILLS_APPLY_REQUEST_SIGNATURE);

    if (match == 0)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] FUN_14111b530 signature not found"
        );
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart =
            hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[SKILL HOOK] Signature did not resolve to function start"
            );
            return;
        }
    }

    g_skillsApplyRequestHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "Skills_Apply_Request",
        "Skills - Apply Request Observation",
        reinterpret_cast<void*>(&Detour_SkillsApplyRequest),
        reinterpret_cast<void**>(&o_SkillsApplyRequest),
        SKILLS_APPLY_REQUEST_SIGNATURE,
        true
    );

    if (g_skillsApplyRequestHook && o_SkillsApplyRequest)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[SKILL HOOK] Registration successful | Target=FUN_14111b530"
        );
    }
    else
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] Registration failed or original function unavailable"
        );
    }
}
