#pragma once

#include <SPF_Logger_API.h>
#include <SPF_Formatting_API.h>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>

// Shared state for logging to the Archipelago bridge, persisted across sessions. Access must be synchronized with g_bridgeLogMutex.
extern SPF_Logger_API* g_loggerAPI;
extern SPF_Formatting_API* g_formattingAPI;
extern SPF_Logger_Handle* g_loggerHandle;

struct PendingBridgeLog
{
    std::string level;
    std::string message;
};

extern std::mutex g_bridgeLogMutex;
extern std::deque<PendingBridgeLog> g_pendingBridgeLogs;
extern size_t g_droppedBridgeLogCount;
inline constexpr size_t MAX_PENDING_BRIDGE_LOGS = 512;

void LogMessage(SPF_LogLevel level, const char* message);
void QueueBridgeLog(SPF_LogLevel level, const char* message);
