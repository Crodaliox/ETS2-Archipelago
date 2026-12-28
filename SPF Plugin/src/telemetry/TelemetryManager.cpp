#include "telemetry/TelemetryManager.h"

#include "core/PluginState.h"
#include "jobs/QuickJobManager.h"
#include "telemetry/GameplayEvents.h"
#include "telemetry/TruckEvents.h"
#include "utils/Logger.h"
#include <cstdio>
#include <type_traits>

SPF_Telemetry_Handle* g_telemetryHandle = nullptr;

SPF_Telemetry_Callback_Handle* g_jobDataCallback = nullptr;
SPF_Telemetry_Callback_Handle* g_jobConstantsCallback = nullptr;
SPF_Telemetry_Callback_Handle* g_gameplayCallback = nullptr;

SPF_Telemetry_Callback_Handle* g_truckDataCallback = nullptr;

// Snapshot the active job's source/destination before the delivery event clears job data.
std::mutex g_jobConstantsMutex;
SPF_JobConstants g_activeJobConstants{};
bool g_activeJobConstantsValid = false;

// TELEMETRY - JOB STATE DETECTION
// ============================================================

// Cache changed job constants so the source/destination are still available
// when SPF emits the one-frame "job.delivered" gameplay event.
static void OnJobConstants(const SPF_JobConstants* data, void* /*userData*/)
{
    if (!data)
        return;

    const bool hasAnyCity =
        data->source_city_id[0] != '\0' ||
        data->source_city[0] != '\0' ||
        data->destination_city_id[0] != '\0' ||
        data->destination_city[0] != '\0';
    if (!hasAnyCity)
        return;

    {
        std::lock_guard<std::mutex> lock(g_jobConstantsMutex);
        g_activeJobConstants = *data;
        g_activeJobConstantsValid = true;
    }
}

bool RefreshActiveJobConstantsSnapshot()
{
    if (!g_coreAPI || !g_coreAPI->telemetry || !g_telemetryHandle ||
        !g_coreAPI->telemetry->Tel_GetJobConstants)
    {
        return false;
    }

    SPF_JobConstants snapshot{};
    // SPF requires sizeof(struct) for ABI-safe population. The return value,
    // if any, is intentionally ignored so this works with void/bool getter variants.
    g_coreAPI->telemetry->Tel_GetJobConstants(
        g_telemetryHandle,
        &snapshot,
        sizeof(snapshot)
    );

    const bool hasAnyCity =
        snapshot.source_city_id[0] != '\0' ||
        snapshot.source_city[0] != '\0' ||
        snapshot.destination_city_id[0] != '\0' ||
        snapshot.destination_city[0] != '\0';
    if (!hasAnyCity)
        return false;

    {
        std::lock_guard<std::mutex> lock(g_jobConstantsMutex);
        g_activeJobConstants = snapshot;
        g_activeJobConstantsValid = true;
    }
    return true;
}


// Callback event-driven : SPF appelle cette fonction lorsque les données
// de mission changent. On ne réagit qu'au changement de on_job.
static void OnJobData(
    const SPF_JobData* data,
    void* user_data
)
{

    if (!data)
        return;

    HandleJobStateChange(data->on_job, "telemetry.job_data");
}

// Petit adaptateur compatible avec un getter Tel_GetJobData qui retourne
// soit void, soit un statut booléen (selon la version de l'API SPF).
template <typename Getter>
static bool ReadInitialJobData(
    Getter getter,
    SPF_Telemetry_Handle* telemetryHandle,
    SPF_JobData& jobData
)
{
    if constexpr (std::is_void_v<decltype(
        getter(telemetryHandle, &jobData, sizeof(jobData))
        )>)
    {
        getter(telemetryHandle, &jobData, sizeof(jobData));
        return true;
    }
    else
    {
        return static_cast<bool>(
            getter(telemetryHandle, &jobData, sizeof(jobData))
            );
    }
}

// Initialise le précédent état avec un snapshot avant d'écouter les
// changements. Ainsi, si le plugin démarre pendant une mission déjà active,
// cette mission ne consomme pas un check reçu après coup.
static bool InitializeJobStateFromTelemetry()
{
    if (!g_coreAPI ||
        !g_coreAPI->telemetry ||
        !g_telemetryHandle ||
        !g_coreAPI->telemetry->Tel_GetJobData)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[QJ JOB] Tel_GetJobData unavailable; first callback will initialize the job state"
        );
        return false;
    }

    SPF_JobData initialJobData{};

    if (!ReadInitialJobData(
        g_coreAPI->telemetry->Tel_GetJobData,
        g_telemetryHandle,
        initialJobData
    ))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[QJ JOB] Initial job data snapshot failed; first callback will initialize the job state"
        );
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_previousOnJob = initialJobData.on_job;
        g_jobStateInitialized = true;
    }

    if (initialJobData.on_job)
        RefreshActiveJobConstantsSnapshot();

    char buffer[192];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ JOB] Initial telemetry snapshot | on_job=%s",
        initialJobData.on_job ? "true" : "false"
    );
    LogMessage(SPF_LOG_INFO, buffer);

    return true;
}

void RegisterTelemetry(const SPF_Core_API* coreAPI)
{
    // ========================================================
    // INITIALISATION DE LA TELEMETRIE
    // ========================================================

    if (!coreAPI->telemetry)
    {
        LogMessage(SPF_LOG_ERROR, "SPF Telemetry API unavailable.");
        return;
    }

    g_telemetryHandle =
        coreAPI->telemetry->Tel_GetContext(PLUGIN_NAME);

    if (!g_telemetryHandle)
    {
        LogMessage(SPF_LOG_ERROR, "Unable to initialize telemetry context.");
        return;
    }

    // Lire l'état initial avant l'inscription aux mises à jour.
    InitializeJobStateFromTelemetry();

    g_jobConstantsCallback =
        coreAPI->telemetry->Tel_RegisterForJobConstants(
            g_telemetryHandle,
            OnJobConstants,
            nullptr
        );

    g_jobDataCallback =
        coreAPI->telemetry->Tel_RegisterForJobData(
            g_telemetryHandle,
            OnJobData,
            nullptr
        );

    g_gameplayCallback =
        coreAPI->telemetry->Tel_RegisterForGameplayEvents(
            g_telemetryHandle,
            OnGameplayEvent,
            nullptr
        );

    g_truckDataCallback =
        coreAPI->telemetry->Tel_RegisterForTruckData(
            g_telemetryHandle,
            OnTruckData,
            nullptr
        );

    if (!g_jobDataCallback)
        LogMessage(SPF_LOG_ERROR, "Job data telemetry callback registration failed.");

    if (!g_jobConstantsCallback)
        LogMessage(SPF_LOG_ERROR, "[DELIVERY CITY] Job constants telemetry callback registration failed.");

    if (!g_gameplayCallback)
        LogMessage(SPF_LOG_ERROR, "Gameplay telemetry callback registration failed.");

    if (!g_truckDataCallback)
        LogMessage(SPF_LOG_ERROR, "[CITY] Truck position telemetry callback registration failed.");
    else
        LogMessage(SPF_LOG_INFO, "[CITY] Truck position telemetry callback registered.");

    if (g_jobDataCallback && g_gameplayCallback && g_truckDataCallback)
    {
        LogMessage(
            SPF_LOG_INFO,
            "Telemetry callbacks successfully registered."
        );
    }
}
