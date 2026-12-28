#pragma once

#include "core/Platform.h"
#include <string>

// Items reçus d'Archipelago et récompenses camion.
bool IsKnownTruckId(const std::string& truckId);
bool HandleReceivedItem(const std::string& message, SOCKET socketHandle);
void ProcessPendingTruckRewards();
