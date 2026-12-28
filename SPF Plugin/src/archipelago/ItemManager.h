#pragma once

#include "core/Platform.h"
#include <string>

// Items received from the Archipelago server are queued here until they can be processed.
bool IsKnownTruckId(const std::string& truckId);
bool HandleReceivedItem(const std::string& message, SOCKET socketHandle);
void ProcessPendingTruckRewards();
