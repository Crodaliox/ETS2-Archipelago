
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

static constexpr const char* QUICK_JOBS_SIGNATURE =
"40 55 41 55 48 83 EC 48 "
"4C 8B 81 88 00 00 00 "
"4C 8B EA 48 8B E9 4D 85 C0";

using QuickJobsInit_t = void(*)(void*, void*);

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

// Quick Jobs hook
static QuickJobsInit_t o_QuickJobsInit = nullptr;
static SPF_Hook_Handle* g_quickJobsInitHook = nullptr;

// Compteur des appels au générateur Quick Jobs.
static std::atomic<uint64_t> g_quickJobsCallCount{ 0 };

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
// QUICK JOBS - DETOUR (OBSERVATION ONLY)
//
// Hook positionné sur FUN_1407b93b0.
//
// Objectif :
// - Observer les structures d'offres.
// - Observer la configuration.
// - Observer les collections de la structure parente.
// - Ne modifier aucune donnée du jeu.
// ============================================================

static void Detour_QuickJobsInit(void* param1, void* param2)
{
    if (!o_QuickJobsInit)
        return;

    if (!param1 || !param2)
    {
        o_QuickJobsInit(param1, param2);
        return;
    }

    const uint64_t callNumber =
        g_quickJobsCallCount.fetch_add(1) + 1;

    const SPF_Hooks_API* hooks =
        g_coreAPI ? g_coreAPI->hooks : nullptr;

    if (!hooks ||
        !hooks->Memory_IsValidAddress ||
        !hooks->Memory_ReadInt64)
    {
        o_QuickJobsInit(param1, param2);
        return;
    }

    const uintptr_t p1 =
        reinterpret_cast<uintptr_t>(param1);

    const uintptr_t p2 =
        reinterpret_cast<uintptr_t>(param2);

    // ========================================================
    // 1. STRUCTURE D'OFFRES : param1
    // ========================================================

    int64_t offersBefore = -1;
    int64_t configValue = 0;
    int64_t requestedRaw = -1;
    int64_t structureTypeRaw = -1;
    int64_t configResource = 0;

    const bool validOffers =
        ReadMemoryInt64(
            hooks,
            p1 + 0x88,
            offersBefore
        );

    const bool validConfig =
        ReadMemoryInt64(
            hooks,
            p1 + 0x10,
            configValue
        );

    bool validRequested = false;
    bool validConfigResource = false;

    if (validConfig && configValue != 0)
    {
        const uintptr_t config =
            static_cast<uintptr_t>(configValue);

        validRequested =
            ReadMemoryInt64(
                hooks,
                config + 0xC0,
                requestedRaw
            );

        validConfigResource =
            ReadMemoryInt64(
                hooks,
                config + 0x50,
                configResource
            );
    }

    const bool validStructureType =
        ReadMemoryInt64(
            hooks,
            p1 + 0x70,
            structureTypeRaw
        );

    // ========================================================
    // 2. STRUCTURE PARENTE : param2
    //
    // D'après FUN_1404ab6d0 :
    //
    // Première collection :
    //   param2 + 0x28 : tableau de pointeurs
    //   param2 + 0x30 : nombre d'éléments
    //
    // Deuxième collection :
    //   param2 + 0x1D68 : tableau de pointeurs
    //   param2 + 0x1D70 : nombre d'éléments
    // ========================================================

    int64_t primaryArray = 0;
    int64_t primaryCount = -1;

    int64_t secondaryArray = 0;
    int64_t secondaryCount = -1;

    const bool validPrimaryArray =
        ReadMemoryInt64(
            hooks,
            p2 + 0x28,
            primaryArray
        );

    const bool validPrimaryCount =
        ReadMemoryInt64(
            hooks,
            p2 + 0x30,
            primaryCount
        );

    const bool validSecondaryArray =
        ReadMemoryInt64(
            hooks,
            p2 + 0x1D68,
            secondaryArray
        );

    const bool validSecondaryCount =
        ReadMemoryInt64(
            hooks,
            p2 + 0x1D70,
            secondaryCount
        );

    // ========================================================
    // 3. LOG AVANT GENERATION
    // ========================================================

    char buffer[1024];

    std::snprintf(
        buffer,
        sizeof(buffer),

        "[QJ TRACE] BEFORE | "
        "call=%llu | "
        "param1=%p | "
        "param2=%p | "
        "config=%p | "
        "offers=%lld | "
        "requested=%u | "
        "structureType=%d | "
        "configResource=%p | "
        "primaryArray=%016llX | "
        "primaryCount=%lld | "
        "secondaryArray=%016llX | "
        "secondaryCount=%lld | "
        "parentReadValid=%d%d%d%d",

        static_cast<unsigned long long>(callNumber),

        param1,
        param2,

        validConfig
        ? reinterpret_cast<void*>(
            static_cast<uintptr_t>(configValue))
        : nullptr,

        static_cast<long long>(
            validOffers ? offersBefore : -1
            ),

        validRequested
        ? static_cast<unsigned int>(
            static_cast<uint32_t>(requestedRaw))
        : 0,

        validStructureType
        ? static_cast<int32_t>(
            static_cast<uint32_t>(structureTypeRaw))
        : -1,

        validConfigResource
        ? reinterpret_cast<void*>(
            static_cast<uintptr_t>(configResource))
        : nullptr,

        static_cast<unsigned long long>(
            static_cast<uint64_t>(primaryArray)
            ),

        static_cast<long long>(primaryCount),

        static_cast<unsigned long long>(
            static_cast<uint64_t>(secondaryArray)
            ),

        static_cast<long long>(secondaryCount),

        validPrimaryArray,
        validPrimaryCount,
        validSecondaryArray,
        validSecondaryCount
    );

    LogMessage(SPF_LOG_INFO, buffer);

    // ========================================================
    // 4. APPEL DE LA FONCTION ORIGINALE
    // ========================================================
    //
    // Aucune modification mémoire.
    // La fonction originale est appelée exactement une fois.
    // ========================================================

    o_QuickJobsInit(param1, param2);

    // ========================================================
    // 5. LECTURE APRES GENERATION
    // ========================================================

    int64_t offersAfter = -1;

    const bool validOffersAfter =
        ReadMemoryInt64(
            hooks,
            p1 + 0x88,
            offersAfter
        );

    std::snprintf(
        buffer,
        sizeof(buffer),

        "[QJ TRACE] AFTER | "
        "call=%llu | "
        "param1=%p | "
        "offers=%lld",

        static_cast<unsigned long long>(callNumber),

        param1,

        static_cast<long long>(
            validOffersAfter ? offersAfter : -1
            )
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// ============================================================
// QUICK JOBS - HOOK REGISTRATION
// ============================================================

static void RegisterQuickJobsHook(const SPF_Core_API* coreAPI)
{
    if (g_quickJobsInitHook)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[QJ HOOK] Already registered"
        );
        return;
    }

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ HOOK] Hooks API unavailable"
        );
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ HOOK] Missing API functions"
        );
        return;
    }

    uintptr_t match =
        hooks->Hook_FindPattern(QUICK_JOBS_SIGNATURE);

    if (match == 0)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ HOOK] Signature not found"
        );
        return;
    }

    char buffer[256];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ HOOK] Signature found at %p",
        reinterpret_cast<void*>(match)
    );

    LogMessage(SPF_LOG_INFO, buffer);

    if (hooks->Hook_GetFunctionStart)
    {
        uintptr_t functionStart =
            hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[QJ HOOK] Signature does not point to function start"
            );
            return;
        }
    }

    g_quickJobsInitHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "QuickJobs_OfferGeneration",
        "Quick Jobs - Offer Generation",
        reinterpret_cast<void*>(&Detour_QuickJobsInit),
        reinterpret_cast<void**>(&o_QuickJobsInit),
        QUICK_JOBS_SIGNATURE,
        true
    );

    if (!g_quickJobsInitHook)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[QJ HOOK] Registration failed"
        );
        return;
    }

    LogMessage(
        SPF_LOG_INFO,
        "[QJ HOOK] Registration successful"
    );

    if (hooks->Hook_IsInstalled)
    {
        const bool installed =
            hooks->Hook_IsInstalled(g_quickJobsInitHook);

        LogMessage(
            SPF_LOG_INFO,
            installed
            ? "[QJ HOOK] Hook is installed"
            : "[QJ HOOK] Hook is not installed yet"
        );
    }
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

    g_quickJobsCallCount.store(0);

    RegisterQuickJobsHook(coreAPI);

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

    g_quickJobsCallCount.store(0);

    g_quickJobsInitHook = nullptr;
    o_QuickJobsInit = nullptr;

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
