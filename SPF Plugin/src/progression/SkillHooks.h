#pragma once

#include <SPF_Plugin.h>
#include <SPF_Hooks_API.h>
#include <atomic>
#include <cstdint>

// Hook for SkillsApplyRequest, to intercept the game's update of the player's skills.
using SkillsApplyRequest_t = void(__fastcall*)(void*, char);
using SkillNumericChange_t = uint8_t(__fastcall*)(void*, int32_t*, int32_t);
using SkillFlagToggle_t = uint8_t(__fastcall*)(void*, int32_t*, uint32_t);

extern SkillsApplyRequest_t o_SkillsApplyRequest;
extern SPF_Hook_Handle* g_skillsApplyRequestHook;
extern SkillNumericChange_t o_SkillNumericChange;
extern SkillFlagToggle_t o_SkillFlagToggle;
extern SPF_Hook_Handle* g_skillNumericChangeHook;
extern SPF_Hook_Handle* g_skillFlagToggleHook;

extern std::atomic<bool> g_skillBlockWarningArmed;
extern std::atomic<int64_t> g_lastSkillBlockWarningAtMs;

void RegisterSkillsApplyRequestHook(const SPF_Core_API* coreAPI);
void RegisterSkillMutationHooks(const SPF_Core_API* coreAPI);
