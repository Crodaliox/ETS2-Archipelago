
#include <SPF_Plugin.h>
#include <SPF_Manifest_API.h>
#include <SPF_Telemetry_API.h>
#include <SPF_Logger_API.h>
#include <SPF_Formatting_API.h>
#include <SPF_Hooks_API.h>

#include <cstring>
#include <cstdint>
#include <cstdio>
#include <atomic>

// ============================================================
// CONFIGURATION
// ============================================================

static constexpr const char* QUICK_JOBS_ROW_SIGNATURE =
"48 89 74 24 10 57 "
"48 81 EC 60 08 00 00 "
"4C 8D 54 24 58 "
"48 8B F2";

using QuickJobsRowUpdate_t = void(*)(void*, uint64_t);

// Limites de sécurité du compteur.
static constexpr int64_t MIN_QUICK_JOBS = 1;
static constexpr int64_t MAX_QUICK_JOBS = 1024;

// ============================================================
// GLOBAL STATE
// ============================================================

static const SPF_Core_API* g_coreAPI = nullptr;

static SPF_Logger_API* g_loggerAPI = nullptr;
static SPF_Formatting_API* g_formattingAPI = nullptr;
static SPF_Logger_Handle* g_loggerHandle = nullptr;

static SPF_Telemetry_Handle* g_telemetryHandle = nullptr;

static SPF_Telemetry_Callback_Handle* g_truckCallback = nullptr;
static SPF_Telemetry_Callback_Handle* g_gameplayCallback = nullptr;

static QuickJobsRowUpdate_t o_QuickJobsRowUpdate = nullptr;
static SPF_Hook_Handle* g_quickJobsRowHook = nullptr;

// ============================================================
// QUICK JOBS DISPLAY LIMIT
// ============================================================

// Nombre maximum de Quick Jobs affichés.
// Valeur initiale : 1.
//
// Cette variable pourra être modifiée par le système
// Archipelago lorsqu'un check sera validé.

static std::atomic<int64_t> g_quickJobsDisplayLimit{ 1 };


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
// QUICK JOBS DISPLAY LIMIT - SETTER
// ============================================================

// Fonction centrale pour modifier le nombre de Quick Jobs.
//
// Exemple :
// SetQuickJobsDisplayLimit(2);
// SetQuickJobsDisplayLimit(3);
//
// Elle pourra être appelée ultérieurement lors de la réception
// d'un check Archipelago.

static void SetQuickJobsDisplayLimit(int64_t newLimit)
{
    // Sécurisation de la valeur.
    if (newLimit < MIN_QUICK_JOBS)
        newLimit = MIN_QUICK_JOBS;

    if (newLimit > MAX_QUICK_JOBS)
        newLimit = MAX_QUICK_JOBS;

    const int64_t previousLimit =
        g_quickJobsDisplayLimit.exchange(newLimit);

    if (previousLimit != newLimit)
    {
        char buffer[256];

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ LIMIT] Display limit changed: %lld -> %lld",
            static_cast<long long>(previousLimit),
            static_cast<long long>(newLimit)
        );

        LogMessage(SPF_LOG_INFO, buffer);
    }
}

// ============================================================
// MEMORY READING
// ============================================================

static bool ReadMemoryInt64(
    const SPF_Hooks_API* hooks,
    uintptr_t address,
    int64_t& value
)
{
    if (!hooks ||
        !hooks->Memory_IsValidAddress ||
        !hooks->Memory_ReadInt64)
    {
        return false;
    }

    if (!hooks->Memory_IsValidAddress(address))
        return false;

    value = hooks->Memory_ReadInt64(address);

    return true;
}

// ============================================================
// QUICK JOBS - ROW UPDATE DETOUR
//
// Hook positionné sur FUN_140fc3a90.
//
// Objectif :
// - Lire le nombre réel d'entrées disponibles.
// - Appliquer temporairement la limite d'affichage.
// - Appeler la fonction originale.
// - Restaurer le compteur original.
// ============================================================

static void Detour_QuickJobsRowUpdate(
    void* param1,
    uint64_t param2
)
{
    if (!o_QuickJobsRowUpdate)
        return;

    if (!param1)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    const SPF_Hooks_API* hooks =
        g_coreAPI ? g_coreAPI->hooks : nullptr;

    const uintptr_t base =
        reinterpret_cast<uintptr_t>(param1);

    // Nombre d'entrées dans la liste.
    // Offset identifié : param1 + 0x2B0.

    const uintptr_t countAddress = base + 0x2B0;

    int64_t originalCount = -1;

    if (!ReadMemoryInt64(
        hooks,
        countAddress,
        originalCount
    ))
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Vérification de cohérence du compteur.
    if (originalCount < 0 ||
        originalCount > MAX_QUICK_JOBS)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Récupération de la limite demandée.
    int64_t requestedLimit =
        g_quickJobsDisplayLimit.load();

    // Sécurisation supplémentaire.
    if (requestedLimit < MIN_QUICK_JOBS)
        requestedLimit = MIN_QUICK_JOBS;

    if (requestedLimit > MAX_QUICK_JOBS)
        requestedLimit = MAX_QUICK_JOBS;

    // On ne peut pas afficher davantage d'offres
    // que celles réellement générées par le jeu.
    const int64_t effectiveCount =
        (originalCount < requestedLimit)
        ? originalCount
        : requestedLimit;

    // Aucune modification nécessaire.
    if (effectiveCount >= originalCount)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Adresse du compteur.
    auto* countPointer =
        reinterpret_cast<volatile int64_t*>(countAddress);

    // Application temporaire de la limite.
    *countPointer = effectiveCount;

    // Appel de la fonction originale avec le compteur limité.
    o_QuickJobsRowUpdate(param1, param2);

    // Restauration du nombre original d'entrées.
    *countPointer = originalCount;

    // ========================================================
    // LOGGING
    // ========================================================


    
    char buffer[320];

    std::snprintf(
        buffer,
        sizeof(buffer),

        "[QJ ROW] index=%llu | originalCount=%lld | "
        "displayLimit=%lld | effectiveCount=%lld | restored",

        static_cast<unsigned long long>(param2),
        static_cast<long long>(originalCount),
        static_cast<long long>(requestedLimit),
        static_cast<long long>(effectiveCount)
    );

    LogMessage(SPF_LOG_INFO, buffer);
    
}

// ============================================================
// QUICK JOBS - HOOK REGISTRATION
// ============================================================

static void RegisterQuickJobsRowHook(
    const SPF_Core_API* coreAPI
)
{
    if (g_quickJobsRowHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ ROW HOOK] Hooks API unavailable"
        );

        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern ||
        !hooks->Hook_Register)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ ROW HOOK] Missing API functions"
        );

        return;
    }

    uintptr_t match =
        hooks->Hook_FindPattern(QUICK_JOBS_ROW_SIGNATURE);

    if (match == 0)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ ROW HOOK] Signature not found"
        );

        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        uintptr_t functionStart =
            hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[QJ ROW HOOK] Invalid function start"
            );

            return;
        }
    }

    g_quickJobsRowHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "QuickJobs_RowUpdate",
        "Quick Jobs - Row Update",
        reinterpret_cast<void*>(&Detour_QuickJobsRowUpdate),
        reinterpret_cast<void**>(&o_QuickJobsRowUpdate),
        QUICK_JOBS_ROW_SIGNATURE,
        true
    );

    LogMessage(
        SPF_LOG_INFO,
        g_quickJobsRowHook
        ? "[QJ ROW HOOK] Registration successful"
        : "[QJ ROW HOOK] Registration failed"
    );
}

// ============================================================
// TELEMETRY CALLBACK: TRUCK DATA
// ============================================================

static void OnTruckData(
    const SPF_TruckData* data,
    void* user_data
)
{
    if (!data ||
        !g_loggerAPI ||
        !g_formattingAPI ||
        !g_loggerHandle)
    {
        return;
    }

    char buffer[256];

    const double speedKmh =
        static_cast<double>(data->speed * 3.6f);

    const double rpm =
        static_cast<double>(data->engine_rpm);

    g_formattingAPI->Fmt_Format(
        buffer,
        sizeof(buffer),
        "Truck | Speed: %.1f km/h | RPM: %.0f",
        speedKmh,
        rpm
    );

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

    if (std::strcmp(event_id, "job.delivered") != 0)
        return;

    if (!g_formattingAPI)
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
        "ETS2 Archipelago telemetry and Quick Jobs hook prototype."
    );

    api->Defaults_SetLogging(handle, "info", true);

    api->Policy_AddRequiredHook(handle, "GameConsole");
}

// ============================================================
// PLUGIN LIFECYCLE
// ============================================================

static void OnLoad(const SPF_Load_API* loadAPI)
{
    if (!loadAPI ||
        !loadAPI->logger ||
        !loadAPI->formatting)
    {
        return;
    }

    g_loggerAPI = loadAPI->logger;
    g_formattingAPI = loadAPI->formatting;

    g_loggerHandle =
        g_loggerAPI->Log_GetContext(PLUGIN_NAME);

    LogMessage(
        SPF_LOG_INFO,
        "ETS2 Archipelago Telemetry loaded."
    );
}

static void OnActivated(const SPF_Core_API* coreAPI)
{
    if (!coreAPI)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "SPF Core API unavailable."
        );

        return;
    }

    g_coreAPI = coreAPI;

    // Définition du nombre de quick job limité
    g_quickJobsDisplayLimit.store(3);

    //g_quickJobsRowCallCount.store(0);

    char buffer[128];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ LIMIT] Initial display limit: %lld",
        static_cast<long long>(g_quickJobsDisplayLimit.load())
    );

    LogMessage(SPF_LOG_INFO, buffer);

    RegisterQuickJobsRowHook(coreAPI);

    // ========================================================
    // INITIALISATION DE LA TELEMETRIE
    // ========================================================

    if (!coreAPI->telemetry)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "SPF Telemetry API unavailable."
        );

        return;
    }

    g_telemetryHandle =
        coreAPI->telemetry->Tel_GetContext(PLUGIN_NAME);

    if (!g_telemetryHandle)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "Unable to initialize telemetry context."
        );

        return;
    }

    g_truckCallback =
        coreAPI->telemetry->Tel_RegisterForTruckData(
            g_telemetryHandle,
            OnTruckData,
            nullptr
        );

    g_gameplayCallback =
        coreAPI->telemetry->Tel_RegisterForGameplayEvents(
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
            "Gameplay telemetry callback registration failed."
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

// ============================================================
// PLUGIN UNLOAD
// ============================================================

static void OnUnload()
{
    LogMessage(
        SPF_LOG_INFO,
        "ETS2 Archipelago Telemetry unloaded."
    );

    g_truckCallback = nullptr;
    g_gameplayCallback = nullptr;
    g_telemetryHandle = nullptr;

    // Réinitialisation de la limite.
    g_quickJobsDisplayLimit.store(1);

    g_quickJobsRowHook = nullptr;
    o_QuickJobsRowUpdate = nullptr;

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
