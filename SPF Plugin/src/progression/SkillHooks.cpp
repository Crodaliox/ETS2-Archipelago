#include "progression/SkillHooks.h"

#include "core/Platform.h"
#include "ui/NotificationManager.h"
#include "utils/Logger.h"

#include <cstdio>
#include <intrin.h>

namespace
{
    constexpr const char* SKILLS_APPLY_REQUEST_SIGNATURE =
        "40 55 53 56 57 41 56 "
        "48 8D 6C 24 C9 "
        "48 81 EC D0 00 00 00 "
        "48 8B D9 84 D2";

    constexpr const char* SKILL_NUMERIC_CHANGE_SIGNATURE =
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

    constexpr const char* SKILL_FLAG_TOGGLE_SIGNATURE =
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

    bool IsSkillHookTargetValid(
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
                "[SKILL] %s signature not found",
                hookLabel
            );
            LogMessage(SPF_LOG_ERROR, buffer);
            return false;
        }

        if (hooks->Hook_GetFunctionStart &&
            hooks->Hook_GetFunctionStart(match) != match)
        {
            char buffer[224]{};
            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL] %s signature did not resolve to function start",
                hookLabel
            );
            LogMessage(SPF_LOG_ERROR, buffer);
            return false;
        }

        return true;
    }
}

SkillsApplyRequest_t o_SkillsApplyRequest = nullptr;
SPF_Hook_Handle* g_skillsApplyRequestHook = nullptr;

SkillNumericChange_t o_SkillNumericChange = nullptr;
SkillFlagToggle_t o_SkillFlagToggle = nullptr;

SPF_Hook_Handle* g_skillNumericChangeHook = nullptr;
SPF_Hook_Handle* g_skillFlagToggleHook = nullptr;

std::atomic<bool> g_skillBlockWarningArmed{ false };
std::atomic<int64_t> g_lastSkillBlockWarningAtMs{ 0 };

// Keep the game's apply-request path untouched. The detour is a transparent
// pass-through; skill rewards are prepared by SkillManager and committed by ETS2.
static void __fastcall Detour_SkillsApplyRequest(
    void* skillScreen,
    char requestConfirmation)
{
    if (o_SkillsApplyRequest)
        o_SkillsApplyRequest(skillScreen, requestConfirmation);
}

// Vanilla skill-point spending is disabled because Archipelago controls skill
// progression. ETS2 can still apply values already placed in each skill's Pending field.
static __declspec(noinline) uint8_t __fastcall Detour_SkillNumericChange(
    void*,
    int32_t*,
    int32_t)
{
    const uintptr_t callerAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
    QueueSkillBlockWarningIfEligible("numeric", callerAddress);
    return 0;
}

static __declspec(noinline) uint8_t __fastcall Detour_SkillFlagToggle(
    void*,
    int32_t*,
    uint32_t)
{
    const uintptr_t callerAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
    QueueSkillBlockWarningIfEligible("flag", callerAddress);
    return 0;
}

void RegisterSkillsApplyRequestHook(const SPF_Core_API* coreAPI)
{
    if (g_skillsApplyRequestHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[SKILL] SPF Hooks API unavailable.");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;
    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[SKILL] Required SPF hook functions unavailable.");
        return;
    }

    const uintptr_t match = hooks->Hook_FindPattern(SKILLS_APPLY_REQUEST_SIGNATURE);
    if (!IsSkillHookTargetValid(hooks, match, "Apply request"))
        return;

    g_skillsApplyRequestHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "Skills_Apply_Request",
        "Skills - Apply Request",
        reinterpret_cast<void*>(&Detour_SkillsApplyRequest),
        reinterpret_cast<void**>(&o_SkillsApplyRequest),
        SKILLS_APPLY_REQUEST_SIGNATURE,
        true
    );

    if (g_skillsApplyRequestHook && o_SkillsApplyRequest)
        LogMessage(SPF_LOG_INFO, "[SKILL] Apply request hook registered.");
    else
        LogMessage(SPF_LOG_ERROR, "[SKILL] Apply request hook registration failed.");
}

void RegisterSkillMutationHooks(const SPF_Core_API* coreAPI)
{
    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[SKILL BLOCK] SPF Hooks API unavailable.");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;
    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[SKILL BLOCK] Required SPF hook functions unavailable.");
        return;
    }

    if (!g_skillNumericChangeHook)
    {
        const uintptr_t match = hooks->Hook_FindPattern(SKILL_NUMERIC_CHANGE_SIGNATURE);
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

            LogMessage(
                g_skillNumericChangeHook ? SPF_LOG_INFO : SPF_LOG_ERROR,
                g_skillNumericChangeHook
                    ? "[SKILL BLOCK] Numeric allocation hook registered."
                    : "[SKILL BLOCK] Numeric allocation hook registration failed."
            );
        }
    }

    if (!g_skillFlagToggleHook)
    {
        const uintptr_t match = hooks->Hook_FindPattern(SKILL_FLAG_TOGGLE_SIGNATURE);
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

            LogMessage(
                g_skillFlagToggleHook ? SPF_LOG_INFO : SPF_LOG_ERROR,
                g_skillFlagToggleHook
                    ? "[SKILL BLOCK] ADR allocation hook registered."
                    : "[SKILL BLOCK] ADR allocation hook registration failed."
            );
        }
    }
}
