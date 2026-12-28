#include "core/PluginLifecycle.h"

#include "archipelago/ArchipelagoManager.h"
#include "archipelago/ItemManager.h"
#include "core/PluginState.h"
#include "jobs/JobHooks.h"
#include "jobs/QuickJobManager.h"
#include "progression/LevelProgression.h"
#include "progression/SkillHooks.h"
#include "progression/SkillManager.h"
#include "telemetry/TelemetryManager.h"
#include "telemetry/TruckEvents.h"
#include "ui/GameLogManager.h"
#include "ui/NotificationManager.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "world/CityDiscovery.h"
#include <chrono>
#include <mutex>

// Le framework appelle ces callbacks lorsque le monde de jeu est chargé
// ou déchargé. Ils évitent de tenter cheat truck depuis les menus.
void OnGameWorldReady()
{
    g_gameWorldReady.store(true);
    g_skillRefreshRequested.store(true, std::memory_order_release);
    g_hasTruckPosition.store(false, std::memory_order_release);
    g_cityCacheReady = false;
    g_cities.clear();
    g_lastCityCacheAttempt = std::chrono::steady_clock::time_point{};

    if (RefreshCityCache())
    {
        LogMessage(SPF_LOG_INFO, "[CITY] City cache initialized for proximity discovery");
    }
    else
    {
        LogMessage(SPF_LOG_INFO, "[CITY] Waiting for Game World city data; cache will retry from OnUpdate");
    }

    LogMessage(SPF_LOG_INFO, "[AP TRUCK] Game world ready; pending truck rewards may be processed when idle");
}

void OnWorldUnloaded()
{
    g_gameWorldReady.store(false);
    // Ne pas réinitialiser g_apSlotReady : le slot Archipelago reste connecté
    // lorsqu'on quitte/recharge une sauvegarde ETS2.
    g_cityCacheReady = false;
    g_cities.clear();
    g_hasTruckPosition.store(false, std::memory_order_release);
    LogMessage(SPF_LOG_INFO, "[CITY] Game world unloaded; city proximity checks paused");
    LogMessage(SPF_LOG_INFO, "[AP TRUCK] Game world unloaded; truck command processing paused");
}

// OnUpdate s'exécute sur le thread du jeu : les calculs de distance et la
// création des LocationChecks y sont effectués, jamais dans le callback telemetry.
void OnUpdate()
{
    if (g_gameWorldReady.load() && !g_cityCacheReady)
    {
        const auto now = std::chrono::steady_clock::now();
        if (g_lastCityCacheAttempt.time_since_epoch().count() == 0 ||
            std::chrono::duration<double>(now - g_lastCityCacheAttempt).count() >= 2.0)
        {
            g_lastCityCacheAttempt = now;
            if (RefreshCityCache())
                LogMessage(SPF_LOG_INFO, "[CITY] City cache initialized for proximity discovery");
        }
    }

    ProcessCityProximity();
    ProcessPendingQuickJobConsumptions();
    ProcessPendingTruckRewards();
    ProcessPendingSkillUpgrades();
}

void BuildManifest(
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
        "ETS2 Archipelago integration with city proximity checks, Quick Jobs, and blocked vanilla skill allocation."
    );

    api->Defaults_SetLogging(handle, "info", true);
    api->Policy_AddConfigurableSystem(handle, "ui");
    //api->Defaults_AddWindow(
    //    handle,
    //    UI_NOTIFICATION_WINDOW_ID,
    //    true,   // visible: the invisible draw callback must run every frame
    //    false,  // interactive: this window is only a notification pump
    //    0.0f, 0.0f, 1.0f, 1.0f,
    //    false,
    //    false
    //);

    api->Defaults_AddWindow(
        handle,
        UI_NOTIFICATION_WINDOW_ID,
        true,   // Toujours visible par défaut
        false,  // Non interactive
        0, 0,   // Position
        400, 300, // Dimensions
        false,
        false
    );

    api->Policy_AddRequiredHook(handle, "GameConsole");
}

// ============================================================
// PLUGIN LIFECYCLE
// ============================================================

void OnLoad(const SPF_Load_API* loadAPI)
{
    if (!loadAPI || !loadAPI->logger || !loadAPI->formatting)
        return;

    g_loggerAPI = loadAPI->logger;
    g_formattingAPI = loadAPI->formatting;
    g_loggerHandle = g_loggerAPI->Log_GetContext(PLUGIN_NAME);

    LogMessage(SPF_LOG_INFO, "ETS2 Archipelago Telemetry loaded.");

    // Restaurer la dernière progression AP connue avant toute connexion réseau.
    LoadLastPluginSession();

    // Démarrage TCP dès le chargement du plugin SPF.
    LogMessage(SPF_LOG_INFO, "[AP TCP] Starting bridge at plugin load.");
    // Démarrage de la communication Archipelago.
    StartArchipelagoBridge();

    LogMessage(
        SPF_LOG_INFO,
        "[AP TCP] OnLoad reached: starting bridge."
    );

}

void OnActivated(const SPF_Core_API* coreAPI)
{
    if (!coreAPI)
    {
        LogMessage(SPF_LOG_ERROR, "SPF Core API unavailable.");
        return;
    }

    g_coreAPI = coreAPI;

    // Track the actual Quick Job selection marker. Generic on_job transitions
    // must not consume a temporary Quick Job item.
    RegisterQuickJobSelectionLogCallback(coreAPI);

    // ========================================================
    // GAME WORLD API - CITY POSITIONS
    // ========================================================

    g_gameWorldAPI = coreAPI->gameworld;
    if (!g_gameWorldAPI)
    {
        LogMessage(SPF_LOG_ERROR, "[CITY] SPF Game World API unavailable; city discovery disabled");
    }
    else
    {
        LogMessage(SPF_LOG_INFO, "[CITY] SPF Game World API acquired");
    }

    if (!coreAPI->console)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP TRUCK] GameConsole API unavailable; incoming truck rewards will remain queued"
        );
    }
    else
    {
        LogMessage(
            SPF_LOG_INFO,
            "[AP TRUCK] GameConsole API available"
        );
    }

    LogMessage(
        SPF_LOG_INFO,
        "[AP] Waiting for Archipelago items and delivery events."
    );

    // Hook d'affichage Quick Jobs.
    RegisterQuickJobsRowHook(coreAPI);

    // Hook d'observation de la validation des compétences.
    RegisterSkillsApplyRequestHook(coreAPI);

    // Vanilla skill allocation is blocked by both mutation detours.
    RegisterSkillMutationHooks(coreAPI);


    // FUN_1404aecf0 calls this after its old-level/new-level comparison.
    // The detour preserves vanilla behavior and queues durable AP level checks.
    RegisterLevelChangedHook(coreAPI);

    RegisterTelemetry(coreAPI);
}

void OnUnload()
{
    g_acceptQuickJobLogEvents.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_quickJobEventMutex);
        g_pendingQuickJobSelections.clear();
        g_pendingMissionStarts.clear();
    }

    g_gameWorldReady.store(false);
    g_skillBlockWarningArmed.store(false, std::memory_order_release);
    g_lastSkillBlockWarningAtMs.store(0, std::memory_order_release);
    g_apSlotReady.store(false);
    g_cityCacheReady = false;
    g_cities.clear();
    g_hasTruckPosition.store(false, std::memory_order_release);

    // Arrêter et attendre le thread réseau avant de sauvegarder l'état final.
    StopArchipelagoBridge();

    if (!SavePluginState())
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP STATE] Failed to save the active session state."
        );
    }

    LogMessage(
        SPF_LOG_INFO,
        "ETS2 Archipelago Telemetry unloaded."
    );

    g_jobDataCallback = nullptr;
    g_gameplayCallback = nullptr;
    g_truckDataCallback = nullptr;
    g_telemetryHandle = nullptr;
    g_gameWorldAPI = nullptr;

    g_gameLogSubscription = nullptr;
    g_gameLogContext = nullptr;
    g_gameLogAPI = nullptr;

    g_quickJobsRowHook = nullptr;
    o_QuickJobsRowUpdate = nullptr;

    g_skillsApplyRequestHook = nullptr;
    o_SkillsApplyRequest = nullptr;
    o_SkillNumericChange = nullptr;
    o_SkillFlagToggle = nullptr;

    g_skillNumericChangeHook = nullptr;
    g_skillFlagToggleHook = nullptr;

    g_levelChangedHook = nullptr;
    o_LevelChanged = nullptr;

    {
        std::lock_guard<std::mutex> lock(g_uiNotificationMutex);
        g_pendingUiNotifications.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_apPlayerNameMutex);
        g_apPlayerName = "Archipelago";
    }

    g_coreAPI = nullptr;
    g_loggerAPI = nullptr;
    g_formattingAPI = nullptr;
    g_loggerHandle = nullptr;
}
