#pragma once

#include <SPF_TelemetryData.h>

// Callback for gameplay events, called from the telemetry thread. This is where we detect when a delivery has been completed, so we can queue a location check for the delivery city and any required delivery cities.
void OnGameplayEvent(const char* event_id, const SPF_GameplayEvents* data, void* user_data);
