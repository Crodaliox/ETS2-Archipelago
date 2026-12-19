
#include <SPF_Plugin.h>
#include <SPF_Manifest_API.h>
#include <SPF_Telemetry_API.h>
#include <SPF_Logger_API.h>
#include <SPF_Formatting_API.h>

#include <cstring>

// ============================================================
// CONFIGURATION
// ============================================================
// ============================================================
// GLOBAL STATE
// ============================================================

static const SPF_Core_API* g_coreAPI = nullptr;

static SPF_Logger_API* g_loggerAPI = nullptr;
static SPF_Formatting_API* g_formattingAPI = nullptr;

static SPF_Logger_Handle* g_loggerHandle = nullptr;

static SPF_Telemetry_Handle* g_telemetryHandle = nullptr;

// Callback handles
static SPF_Telemetry_Callback_Handle* g_truckCallback = nullptr;
static SPF_Telemetry_Callback_Handle* g_gameplayCallback = nullptr;

// ============================================================
// LOGGING
// ============================================================

static void LogMessage(SPF_LogLevel level, const char* message)
{
    if (!g_loggerAPI || !g_loggerHandle || !message)
        return;

    g_loggerAPI->Log(g_loggerHandle, level, message);
}

// ============================================================
// TELEMETRY CALLBACK: TRUCK DATA
// ============================================================

static void OnTruckData(
    const SPF_TruckData* data,
    void* user_data
)
{
    if (!data || !g_loggerAPI || !g_formattingAPI || !g_loggerHandle)
        return;

    char buffer[256];

    // Speed is provided in meters per second
    const double speedKmh = static_cast<double>(data->speed * 3.6f);
    const double rpm = static_cast<double>(data->engine_rpm);

    g_formattingAPI->Fmt_Format(
        buffer,
        sizeof(buffer),
        "Truck | Speed: %.1f km/h | RPM: %.0f",
        speedKmh,
        rpm
    );

    // Avoid flooding the logs: maximum once per second
    g_loggerAPI->LogThrottled(
        g_loggerHandle,
        SPF_LOG_INFO,
        "truck.telemetry",
        1000,
        buffer
    );
}

// ============================================================
// TELEMETRY CALLBACK: GAMEPLAY EVENTS
// ============================================================

static void OnGameplayEvent(
    const char* event_id,
    const SPF_GameplayEvents* data,
    void* user_data
)
{
    if (!event_id || !data)
        return;

    // We only want completed truck deliveries
    if (std::strcmp(event_id, "job.delivered") != 0)
        return;

    const auto& delivery = data->job_delivered;

    char buffer[512];

    g_formattingAPI->Fmt_Format(
        buffer,
        sizeof(buffer),

        "========== DELIVERY DETECTED ==========\n"
        "Revenue: %lld EUR\n"
        "XP earned: %d\n"
        "Cargo damage: %.1f%%\n"
        "Distance: %.1f km\n"
        "Delivery time: %u in-game minutes\n"
        "Auto parking: %s\n"
        "Auto loading: %s\n"
        "=======================================",

        static_cast<long long>(delivery.revenue),
        static_cast<int>(delivery.earned_xp),
        static_cast<double>(delivery.cargo_damage * 100.0f),
        static_cast<double>(delivery.distance_km),
        static_cast<unsigned int>(delivery.delivery_time),
        delivery.auto_park_used ? "Yes" : "No",
        delivery.auto_load_used ? "Yes" : "No"
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// ============================================================
// PLUGIN MANIFEST
// ============================================================

static void BuildManifest(
    SPF_Manifest_Builder_Handle* handle,
    const SPF_Manifest_Builder_API* api
)
{
    api->Info_SetName(handle, PLUGIN_NAME);
    api->Info_SetVersion(handle, PLUGIN_VERSION);
    api->Info_SetMinFrameworkVersion(handle, "1.2.8");

    api->Info_SetAuthor(handle, "ETS2 Archipelago");

    api->Info_SetDescriptionLiteral(
        handle,
        "ETS2 Archipelago telemetry prototype."
    );

    api->Defaults_SetLogging(handle, "info", true);
}

// ============================================================
// PLUGIN LIFECYCLE
// ============================================================

static void OnLoad(const SPF_Load_API* loadAPI)
{
    if (!loadAPI || !loadAPI->logger || !loadAPI->formatting)
        return;

    g_loggerAPI = loadAPI->logger;
    g_formattingAPI = loadAPI->formatting;

    g_loggerHandle = g_loggerAPI->Log_GetContext(PLUGIN_NAME);

    LogMessage(
        SPF_LOG_INFO,
        "ETS2 Archipelago Telemetry loaded."
    );
}

static void OnActivated(const SPF_Core_API* coreAPI)
{
    if (!coreAPI || !coreAPI->telemetry)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "SPF Telemetry API unavailable."
        );
        return;
    }

    g_coreAPI = coreAPI;

    // Create our telemetry context
    g_telemetryHandle =
        g_coreAPI->telemetry->Tel_GetContext(PLUGIN_NAME);

    if (!g_telemetryHandle)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "Unable to initialize telemetry context."
        );
        return;
    }

    // Register truck data callback
    g_truckCallback =
        g_coreAPI->telemetry->Tel_RegisterForTruckData(
            g_telemetryHandle,
            OnTruckData,
            nullptr
        );

    // Register gameplay event callback
    g_gameplayCallback =
        g_coreAPI->telemetry->Tel_RegisterForGameplayEvents(
            g_telemetryHandle,
            OnGameplayEvent,
            nullptr
        );

    if (!g_truckCallback)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "Truck telemetry callback registration failed."
        );
    }

    if (!g_gameplayCallback)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "Gameplay event callback registration failed."
        );
    }

    if (g_truckCallback && g_gameplayCallback)
    {
        LogMessage(
            SPF_LOG_INFO,
            "Telemetry callbacks successfully registered."
        );
    }
}

static void OnUnload()
{
    LogMessage(
        SPF_LOG_INFO,
        "ETS2 Archipelago Telemetry unloaded."
    );

    // SPF automatically cleans up callback subscriptions
    // when the telemetry context is destroyed.

    g_truckCallback = nullptr;
    g_gameplayCallback = nullptr;
    g_telemetryHandle = nullptr;

    g_coreAPI = nullptr;
    g_loggerAPI = nullptr;
    g_formattingAPI = nullptr;
    g_loggerHandle = nullptr;
}

// ============================================================
// SPF EXPORTS
// ============================================================

extern "C"
{

    SPF_PLUGIN_EXPORT bool SPF_GetManifestAPI(
        SPF_Manifest_API* out_api
    )
    {
        if (!out_api)
            return false;

        out_api->BuildManifest = BuildManifest;

        return true;
    }

    SPF_PLUGIN_EXPORT bool SPF_GetPlugin(
        SPF_Plugin_Exports* exports
    )
    {
        if (!exports)
            return false;

        exports->OnLoad = OnLoad;
        exports->OnActivated = OnActivated;
        exports->OnUnload = OnUnload;

        exports->OnUpdate = nullptr;
        exports->OnRegisterUI = nullptr;
        exports->OnSettingChanged = nullptr;
        exports->OnGameWorldReady = nullptr;
        exports->OnLanguageChanged = nullptr;
        exports->OnWorldUnloaded = nullptr;

        return true;
    }

}
