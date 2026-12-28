#pragma once

#include <SPF_Plugin.h>
#include <SPF_Telemetry_API.h>
#include <SPF_TelemetryData.h>
#include <mutex>

// Contexte télémétrie, callbacks SPF et instantané de la mission active.
extern SPF_Telemetry_Handle* g_telemetryHandle;
extern SPF_Telemetry_Callback_Handle* g_jobDataCallback;
extern SPF_Telemetry_Callback_Handle* g_jobConstantsCallback;
extern SPF_Telemetry_Callback_Handle* g_gameplayCallback;
extern SPF_Telemetry_Callback_Handle* g_truckDataCallback;

extern std::mutex g_jobConstantsMutex;
extern SPF_JobConstants g_activeJobConstants;
extern bool g_activeJobConstantsValid;

bool RefreshActiveJobConstantsSnapshot();
void RegisterTelemetry(const SPF_Core_API* coreAPI);
