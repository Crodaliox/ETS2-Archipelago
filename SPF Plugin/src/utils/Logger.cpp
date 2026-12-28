#include "utils/Logger.h"

#include <cstring>

SPF_Logger_API* g_loggerAPI = nullptr;
SPF_Formatting_API* g_formattingAPI = nullptr;
SPF_Logger_Handle* g_loggerHandle = nullptr;

static std::mutex g_spfLogMutex;

std::mutex g_bridgeLogMutex;
std::deque<PendingBridgeLog> g_pendingBridgeLogs;
size_t g_droppedBridgeLogCount = 0;

// ------------------------------------------------------------
// LOGGING
// ------------------------------------------------------------

static const char* GetBridgeLogLevelName(SPF_LogLevel level)
{
    if (level == SPF_LOG_ERROR)
        return "error";
    if (level == SPF_LOG_WARN)
        return "warning";
    return "info";
}

// Only relay the four Archipelago-related message groups requested:
// 1) TCP connection/disconnection and bridge handshake,
// 2) Archipelago slot connection state,
// 3) final delivery-city goal configuration/progress.
// All other plugin logs remain visible in SPF, but are not copied to AP.
static bool ShouldForwardToArchipelagoConsole(const char* message)
{
    if (!message)
        return false;

    static constexpr const char* ALLOWED_PREFIXES[] =
    {
        "[AP TCP]",
        "[AP SESSION]",
        "[AP GOAL]",
        "[AP GOAL CONFIG]",
        "[AP DELIVERY CITY]"
    };

    for (const char* prefix : ALLOWED_PREFIXES)
    {
        if (std::strncmp(message, prefix, std::strlen(prefix)) == 0)
            return true;
    }

    return false;
}

void LogMessage(SPF_LogLevel level, const char* message)
{
    if (!message)
        return;

    // Preserve the original SPF console output.
    {
        std::lock_guard<std::mutex> lock(g_spfLogMutex);
        if (g_loggerAPI && g_loggerHandle)
            g_loggerAPI->Log(g_loggerHandle, level, message);
    }

    // Forward only the explicitly requested Archipelago events. All unrelated
    // plugin diagnostics continue to appear in SPF, but stay out of AP chat.
    // Never send TCP data from a telemetry or UI callback thread.
    if (ShouldForwardToArchipelagoConsole(message))
    {
        std::lock_guard<std::mutex> lock(g_bridgeLogMutex);
        if (g_pendingBridgeLogs.size() >= MAX_PENDING_BRIDGE_LOGS)
        {
            g_pendingBridgeLogs.pop_front();
            ++g_droppedBridgeLogCount;
        }

        g_pendingBridgeLogs.push_back(PendingBridgeLog{
            GetBridgeLogLevelName(level),
            message
            });
    }
}

void QueueBridgeLog(
    SPF_LogLevel level,
    const char* message
)
{
    LogMessage(level, message);
}
