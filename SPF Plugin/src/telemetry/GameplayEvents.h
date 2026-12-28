#pragma once

#include <SPF_TelemetryData.h>

void OnGameplayEvent(const char* event_id, const SPF_GameplayEvents* data, void* user_data);
