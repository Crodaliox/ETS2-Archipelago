#include "ui/GameLogManager.h"

#include "jobs/QuickJobManager.h"
#include "utils/Logger.h"

const SPF_GameLog_API* g_gameLogAPI = nullptr;
SPF_GameLog_Handle* g_gameLogContext = nullptr;
SPF_GameLog_Callback_Handle* g_gameLogSubscription = nullptr;

void RegisterQuickJobSelectionLogCallback(const SPF_Core_API* coreAPI)
{
    if (!coreAPI || !coreAPI->gamelog)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] SPF GameLog API unavailable; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_gameLogAPI = coreAPI->gamelog;
    if (!g_gameLogAPI->GLog_GetContext || !g_gameLogAPI->GLog_RegisterCallback)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] SPF GameLog API is missing required functions; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_gameLogContext = g_gameLogAPI->GLog_GetContext(PLUGIN_NAME);
    if (!g_gameLogContext)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] Could not get SPF GameLog context; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_gameLogSubscription = g_gameLogAPI->GLog_RegisterCallback(
        g_gameLogContext,
        OnQuickJobGameLogLine,
        nullptr
    );

    if (!g_gameLogSubscription)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] Could not register GameLog callback; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_acceptQuickJobLogEvents.store(true, std::memory_order_release);
    LogMessage(SPF_LOG_INFO,
        "[QJ JOB] GameLog callback registered; waiting for '[job selection]' before consuming temporary Quick Jobs");
}
