#pragma once

#include "core/Platform.h"
#include <chrono>
#include <deque>
#include <mutex>
#include <string>

// Location checks awaiting acknowledgement; saved with the plugin state.
struct PendingLocationCheck
{
    std::string eventId;
    std::string locationName;
    std::string jsonLine;
    std::chrono::steady_clock::time_point nextAttempt;
};

extern std::mutex g_locationCheckMutex;
extern std::deque<PendingLocationCheck> g_pendingLocationChecks;

bool SendPendingLocationChecks(SOCKET socketHandle);
void HandleLocationAck(const std::string& message);