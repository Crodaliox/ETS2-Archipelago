#include <winsock2.h>
#include <ws2tcpip.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <SPF_Plugin.h>
#include <SPF_Manifest_API.h>
#include <SPF_Telemetry_API.h>
#include <SPF_TelemetryData.h>
#include <SPF_GameWorld_API.h>
#include <SPF_Logger_API.h>
#include <SPF_Formatting_API.h>
#include <SPF_Hooks_API.h>
#include <SPF_GameConsole_API.h>
#include <SPF_GameLog_API.h>
#include <SPF_UI_API.h>

#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <atomic>
#include <mutex>
#include <type_traits>
#include <thread>
#include <chrono>
#include <cmath>
#include <limits>
#include <condition_variable>
#include <string>
#include <vector>
#include <utility>
#include <deque>
#include <set>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <exception>
#include <intrin.h>

#pragma comment(lib, "Ws2_32.lib")

// ============================================================
// CONFIGURATION
// ============================================================

static constexpr const char* QUICK_JOBS_ROW_SIGNATURE =
"48 89 74 24 10 57 "
"48 81 EC 60 08 00 00 "
"4C 8D 54 24 58 "
"48 8B F2";



using QuickJobsRowUpdate_t = void(*)(void*, uint64_t);

static constexpr int64_t MAX_QUICK_JOBS = 1024;


static constexpr const char* SKILLS_APPLY_REQUEST_SIGNATURE =
"40 55 53 56 57 41 56 "
"48 8D 6C 24 C9 "
"48 81 EC D0 00 00 00 "
"48 8B D9 84 D2";

using SkillsApplyRequest_t = void(__fastcall*)(void*, char);

static constexpr const char* SKILL_NUMERIC_CHANGE_SIGNATURE =
"48 89 5C 24 08 "
"48 89 74 24 10 "
"57 "
"48 83 EC 20 "
"48 8B 01 "
"48 8B F2 "
"8B 12 "
"41 8B D8 "
"48 8B F9 "
"FF 50 50";

static constexpr const char* SKILL_FLAG_TOGGLE_SIGNATURE =
"48 89 5C 24 08 "
"48 89 74 24 10 "
"57 "
"48 83 EC 20 "
"48 8B 01 "
"48 8B F2 "
"8B 12 "
"41 8B F8 "
"48 8B D9 "
"FF 50 50";

// FUN_1404aed60 (RVA 0x004AED60): called by FUN_1404aecf0 only
// after the game's calculated level differs from the previous level.
// RCX = player context, EDX = newly calculated level.
static constexpr const char* LEVEL_CHANGED_SIGNATURE =
"48 89 5C 24 10 "
"48 89 74 24 18 "
"57 "
"48 83 EC 40 "
"8B F2 "
"48 8B F9 "
"48 8B D1 "
"48 8B 89 B8 07 00 00";

using LevelChanged_t = void(__fastcall*)(void*, int32_t);


// ============================================================
// GLOBAL STATE
// ============================================================

static const SPF_Core_API* g_coreAPI = nullptr;

static SPF_Logger_API* g_loggerAPI = nullptr;
static SPF_Formatting_API* g_formattingAPI = nullptr;
static SPF_Logger_Handle* g_loggerHandle = nullptr;

static SPF_Telemetry_Handle* g_telemetryHandle = nullptr;

static SPF_Telemetry_Callback_Handle* g_jobDataCallback = nullptr;
static SPF_Telemetry_Callback_Handle* g_jobConstantsCallback = nullptr;
static SPF_Telemetry_Callback_Handle* g_gameplayCallback = nullptr;

// GameLog is used to distinguish an actual Quick Job selection from any other
// transition to SPF_JobData::on_job == true (e.g. Freight Market).
static const SPF_GameLog_API* g_gameLogAPI = nullptr;
static SPF_GameLog_Handle* g_gameLogContext = nullptr;
static SPF_GameLog_Callback_Handle* g_gameLogSubscription = nullptr;
static std::atomic<bool> g_acceptQuickJobLogEvents{ false };

// The GameLog callback and telemetry callback can arrive in either order.
// Keep short-lived timestamps and pair a '[job selection]' log event with the
// corresponding false -> true job-state transition on the game thread.
static std::mutex g_quickJobEventMutex;
static std::deque<std::chrono::steady_clock::time_point> g_pendingQuickJobSelections;
static std::deque<std::chrono::steady_clock::time_point> g_pendingMissionStarts;
static constexpr auto QUICK_JOB_EVENT_MATCH_WINDOW = std::chrono::seconds(5);
static constexpr size_t MAX_PENDING_QUICK_JOB_EVENTS = 16;

// Snapshot the active job's source/destination before the delivery event clears job data.
static std::mutex g_jobConstantsMutex;
static SPF_JobConstants g_activeJobConstants{};
static bool g_activeJobConstantsValid = false;

static QuickJobsRowUpdate_t o_QuickJobsRowUpdate = nullptr;
static SPF_Hook_Handle* g_quickJobsRowHook = nullptr;

static SkillsApplyRequest_t o_SkillsApplyRequest = nullptr;
static SPF_Hook_Handle* g_skillsApplyRequestHook = nullptr;

// FUN_1408153B0 returns its success/failure flag in AL. The third
// argument is read from R8D and represents the requested numeric level.
using SkillNumericChange_t =
uint8_t(__fastcall*)(void*, int32_t*, int32_t);

// FUN_140815650 returns its success/failure flag in AL. The third
// argument is the ADR/flag option index.
using SkillFlagToggle_t =
uint8_t(__fastcall*)(void*, int32_t*, uint32_t);

static SkillNumericChange_t o_SkillNumericChange = nullptr;
static SkillFlagToggle_t o_SkillFlagToggle = nullptr;

static SPF_Hook_Handle* g_skillNumericChangeHook = nullptr;
static SPF_Hook_Handle* g_skillFlagToggleHook = nullptr;

static LevelChanged_t o_LevelChanged = nullptr;
static SPF_Hook_Handle* g_levelChangedHook = nullptr;

// Use the type stored by SPF_Notification_Params so each queued notification
// can choose its own severity (success, info, warning, or error).
using UiNotificationType =
decltype(((SPF_Notification_Params*)nullptr)->type);

struct PendingUiNotification
{
    std::string message;
    UiNotificationType type;
};

// Persistent connection-state warnings. These handles are created and hidden
// only from DrawNotificationPump, i.e. on the SPF UI thread.
static SPF_Notification_Handle g_bridgeDisconnectedWarningHandle = nullptr;
static SPF_Notification_Handle g_slotDisconnectedWarningHandle = nullptr;
static SPF_Notification_Handle g_archipelagoServerDisconnectedWarningHandle = nullptr;

// ============================================================
// CITY DISCOVERY - REAL-TIME PROXIMITY
// ============================================================
// Archipelago rule: a city is considered discovered when the truck is at or
// inside city_discovery_radius from its Game World centre (horizontal X/Z).
// This is an Archipelago progression rule; it does not read ETS2's internal
// visited-city flag or claim that ETS2 has displayed its own discovery popup.

// Le rayon est fourni par les options de slot Archipelago (YAML).
// Valeur de secours si le client Python n'est pas encore connecté.
static std::atomic<double> g_cityDiscoveryRadiusMeters{ 1000.0 };
static std::atomic<bool> g_cityDiscoveryRadiusReceived{ false };
static std::atomic<bool> g_apSlotReady{ false };
// Distinguish the initial "waiting for a slot" state from a real server
// disconnection after a successful Archipelago slot connection.
static std::atomic<bool> g_apSlotEverConnected{ false };
static std::atomic<bool> g_apServerDisconnectedAfterConnection{ false };
static constexpr double MIN_CITY_DISCOVERY_RADIUS_METERS = 100.0;
static constexpr double MAX_CITY_DISCOVERY_RADIUS_METERS = 5000.0;

static SPF_GameWorld_API* g_gameWorldAPI = nullptr;
static SPF_Telemetry_Callback_Handle* g_truckDataCallback = nullptr;

static std::atomic<double> g_truckX{ 0.0 };
static std::atomic<double> g_truckZ{ 0.0 };
static std::atomic<bool> g_hasTruckPosition{ false };

struct CityProximityInfo
{
    uint32_t index = 0;
    uint32_t uid = 0;
    std::string rawName;
    std::string canonicalName;
    double x = 0.0;
    double z = 0.0;
    bool hasPosition = false;
    bool supportedByWorld = false;
    bool proximityTriggered = false;
};

static std::vector<CityProximityInfo> g_cities;
static bool g_cityCacheReady = false;
static std::chrono::steady_clock::time_point g_lastCityCacheAttempt{};
static std::chrono::steady_clock::time_point g_lastCityRangeLog{};

// Villes déjà attribuées pour la session Archipelago courante.
// Protégé par g_progressMutex et sauvegardé dans le fichier de session.
static std::set<std::string> g_discoveredCities;

// Cities in which the player has completed at least one delivery.
// This is separate from proximity-based city discovery and is persisted per AP session.
static std::set<std::string> g_deliveryCities;
// Exact per-seed set of cities required by the final objective.
// Protected by g_progressMutex and supplied by Archipelago slot data.
static std::set<std::string> g_requiredDeliveryCities;
static std::atomic<bool> g_deliveryCityGoalCitiesReceived{ false };

// ============================================================
// QUICK JOBS PROGRESSION STATE
// ============================================================

// Items Archipelago actuellement appliqués.
// Ces valeurs sont restaurées depuis le fichier de progression du slot.
static int64_t g_permanentQuickJobs = 0;
static int64_t g_temporaryQuickJobsAvailable = 0;

// Récompenses camion reçues d'Archipelago mais pas encore exécutées.
// Cette file est protégée par g_progressMutex et persistée avec la session.
static std::deque<std::string> g_pendingTruckRewards;

// Le monde doit être chargé et aucune mission ne doit être active
// avant d'envoyer une commande "cheat truck".
static std::atomic<bool> g_gameWorldReady{ false };

// Skill warnings are disabled until an actual level transition to level 1 or higher
// has been observed. The game-world gate is checked separately at dispatch time.
static std::atomic<bool> g_skillBlockWarningArmed{ false };
static std::atomic<int64_t> g_lastSkillBlockWarningAtMs{ 0 };
static constexpr int64_t SKILL_BLOCK_WARNING_COOLDOWN_MS = 1000;

// Etat précédent de SPF_JobData::on_job.
static bool g_jobStateInitialized = false;
static bool g_previousOnJob = false;

// Synchronise les accès aux compteurs, à la session et à l'index ReceivedItems.
static std::mutex g_progressMutex;

static std::atomic<int64_t> g_quickJobsDisplayLimit{ 0 };

// Identité de la session AP active et prochain index attendu.
static std::string g_activeSessionId;
static uint64_t g_nextItemIndex = 0;

// Compteur de livraisons terminées pour la session Archipelago.
static uint64_t g_deliveryCheckCounter = 0;

// Configuration reçue depuis les options YAML du slot Archipelago.
static constexpr uint64_t DEFAULT_DELIVERY_LOCATION_COUNT = 2;
static constexpr uint64_t MAX_DELIVERY_LOCATIONS = 1000;

static std::atomic<uint64_t> g_deliveryLocationCount{
    DEFAULT_DELIVERY_LOCATION_COUNT
};

static std::atomic<bool> g_deliveryLocationCountReceived{ false };

// Number of level progression Locations configured by the Archipelago slot.
static constexpr uint64_t DEFAULT_LEVEL_LOCATION_COUNT = 36;
static constexpr uint64_t MAX_LEVEL_LOCATIONS = 150;

static std::atomic<uint64_t> g_levelLocationCount{
    DEFAULT_LEVEL_LOCATION_COUNT
};

static std::atomic<bool> g_levelLocationCountReceived{ false };

// Final delivery-city goal and city-selection mode received from Archipelago slot data.
// 0 = destination only, 1 = source and destination, 2 = source only.
static constexpr uint64_t DEFAULT_DELIVERY_CITIES_GOAL = 15;
static constexpr uint64_t MAX_DELIVERY_CITIES_GOAL = 1000;
static std::atomic<uint64_t> g_deliveryCitiesGoal{ DEFAULT_DELIVERY_CITIES_GOAL };
static std::atomic<uint64_t> g_deliveryCityCountingMode{ 0 };
static std::atomic<bool> g_deliveryCitiesGoalReceived{ false };
static std::atomic<bool> g_deliveryCityCountingReceived{ false };
static std::atomic<bool> g_deliveryCityGoalCompletionPending{ false };
static constexpr const char* DELIVERY_CITY_GOAL_EVENT_ID = "ets2-delivery-cities-goal";

// Highest level for which a Location check has been queued in this AP session.
// Protected by g_progressMutex and persisted in the session state file.
static uint64_t g_highestLevelCheckQueued = 0;

// Number of Archipelago skill-upgrade items received for each ETS2 skill.
// Five counters represent numeric ranks; ADR uses its counter to unlock the
// first N ADR option bits. All counters are persisted per AP session.
static constexpr uint32_t MAX_SKILL_UPGRADES_PER_CATEGORY = 6;
static constexpr const char* SKILL_STATE_KEYS[] = {
    "skill_upgrade_long_distance",
    "skill_upgrade_high_value",
    "skill_upgrade_fragile",
    "skill_upgrade_just_in_time",
    "skill_upgrade_eco_driving",
    "skill_upgrade_adr"
};
static uint32_t g_skillUpgradeCounts[6]{};
// Snapshot of the profile's vanilla skill values captured before the first AP
// upgrade. Keeping it per session makes AP upgrades additive without ever
// reducing skills that were already present in the profile.
static uint32_t g_skillBaseValues[6]{};
static bool g_skillBaseValuesInitialized = false;
static std::atomic<bool> g_skillRefreshRequested{ false };

// ============================================================
// PENDING ARCHIPELAGO LOCATION CHECKS
// ============================================================

struct PendingLocationCheck
{
    std::string eventId;
    std::string locationName;
    std::string jsonLine;
    std::chrono::steady_clock::time_point nextAttempt;
};

static std::mutex g_locationCheckMutex;
static std::deque<PendingLocationCheck> g_pendingLocationChecks;

// ============================================================
// ARCHIPELAGO TCP BRIDGE
// ============================================================

static constexpr const char* AP_BRIDGE_HOST = "127.0.0.1";
static constexpr unsigned short AP_BRIDGE_PORT = 39821;
static constexpr int AP_BRIDGE_PROTOCOL = 1;

static std::atomic<bool> g_bridgeStop{ false };
static std::atomic<bool> g_bridgeConnected{ false };

static std::thread g_bridgeThread;

static std::mutex g_bridgeWaitMutex;
static std::condition_variable g_bridgeWaitCv;

static std::mutex g_spfLogMutex;

// SPF log messages are forwarded to the Archipelago client over the existing
// bridge. Producers only enqueue; the TCP worker is the sole network sender.
struct PendingBridgeLog
{
    std::string level;
    std::string message;
};

static std::mutex g_bridgeLogMutex;
static std::deque<PendingBridgeLog> g_pendingBridgeLogs;
static size_t g_droppedBridgeLogCount = 0;
static constexpr size_t MAX_PENDING_BRIDGE_LOGS = 512;

// ============================================================
// ARCHIPELAGO ITEM NOTIFICATIONS
// ============================================================
// Bridge/network callbacks only enqueue text. UI_ShowNotification is called
// from the SPF UI draw callback, never from the TCP worker thread.
static std::mutex g_apPlayerNameMutex;
static std::string g_apPlayerName = "Archipelago";
static std::mutex g_uiNotificationMutex;
static std::deque<PendingUiNotification> g_pendingUiNotifications;
static constexpr size_t MAX_PENDING_UI_NOTIFICATIONS = 64;
static constexpr const char* UI_NOTIFICATION_WINDOW_ID = "NotificationPump";

// Forward declarations shared by the bridge and telemetry handlers.
static void SetQuickJobsDisplayLimit(int64_t newLimit);
static bool SavePluginState();
static bool LoadPluginStateForSession(const std::string& sessionId);
static void LoadLastPluginSession();
static void HandleLocationAck(const std::string& message);
static void QueueReceivedItemNotification(
    const std::string& itemName,
    const std::string& sourcePlayerName,
    const std::string& sourceLocationName
);
static bool HandleReceivedItem(const std::string& message, SOCKET socketHandle);
static void ProcessPendingTruckRewards();
static void ProcessPendingSkillUpgrades();
static void QueueCityDiscoveryLocationCheck(const std::string& cityName);
static void QueueDeliveryCityLocationCheck(const std::string& cityName);
static size_t CountCompletedRequiredDeliveryCitiesLocked();
static void QueueDeliveryCityLocationChecks(const SPF_JobConstants& jobConstants);
static bool RefreshActiveJobConstantsSnapshot();
static void OnJobConstants(const SPF_JobConstants* data, void* userData);
static void OnQuickJobGameLogLine(const char* message, void* userData);
static void RegisterQuickJobSelectionLogCallback(const SPF_Core_API* coreAPI);
static void ProcessPendingQuickJobConsumptions();
static void ProcessCityProximity();
static void OnTruckData(const SPF_TruckData* truckData, void* userData);
static bool RefreshCityCache();
static void OnUpdate();
static void OnGameWorldReady();
static void OnWorldUnloaded();

// ------------------------------------------------------------
// LOGGING
// ------------------------------------------------------------

static const char* GetBridgeLogLevelName(SPF_LogLevel level)
{
    if (level == SPF_LOG_ERROR)
        return "error";
    if (level == SPF_LOG_WARN)
        return "warning";
    return "info";
}

// Only relay the four Archipelago-related message groups requested:
// 1) TCP connection/disconnection and bridge handshake,
// 2) Archipelago slot connection state,
// 3) final delivery-city goal configuration/progress.
// All other plugin logs remain visible in SPF, but are not copied to AP.
static bool ShouldForwardToArchipelagoConsole(const char* message)
{
    if (!message)
        return false;

    static constexpr const char* ALLOWED_PREFIXES[] =
    {
        "[AP TCP]",
        "[AP SESSION]",
        "[AP GOAL]",
        "[AP GOAL CONFIG]",
        "[AP DELIVERY CITY]"
    };

    for (const char* prefix : ALLOWED_PREFIXES)
    {
        if (std::strncmp(message, prefix, std::strlen(prefix)) == 0)
            return true;
    }

    return false;
}

static void LogMessage(SPF_LogLevel level, const char* message)
{
    if (!message)
        return;

    // Preserve the original SPF console output.
    {
        std::lock_guard<std::mutex> lock(g_spfLogMutex);
        if (g_loggerAPI && g_loggerHandle)
            g_loggerAPI->Log(g_loggerHandle, level, message);
    }

    // Forward only the explicitly requested Archipelago events. All unrelated
    // plugin diagnostics continue to appear in SPF, but stay out of AP chat.
    // Never send TCP data from a telemetry or UI callback thread.
    if (ShouldForwardToArchipelagoConsole(message))
    {
        std::lock_guard<std::mutex> lock(g_bridgeLogMutex);
        if (g_pendingBridgeLogs.size() >= MAX_PENDING_BRIDGE_LOGS)
        {
            g_pendingBridgeLogs.pop_front();
            ++g_droppedBridgeLogCount;
        }

        g_pendingBridgeLogs.push_back(PendingBridgeLog{
            GetBridgeLogLevelName(level),
            message
            });
    }
}

static void QueueBridgeLog(
    SPF_LogLevel level,
    const char* message
)
{
    LogMessage(level, message);
}


// ============================================================
// TRUCK REWARD ITEM MAPPING
// ============================================================

// Convention côté client Python : item_kind = "truck_<truck_id>".
// Les truck_id ci-dessous sont exactement les arguments acceptés par
// la commande ETS2 "cheat truck <truck_id>".
struct TruckItemMapping
{
    const char* itemKind;
    const char* truckId;
};

static constexpr TruckItemMapping TRUCK_ITEM_MAPPINGS[] =
{
    { "truck_daf",                    "daf" },
    { "truck_daf_2021",               "daf_2021" },
    { "truck_daf_xd",                 "daf_xd" },
    { "truck_daf_xf_electric",        "daf_xf_electric" },
    { "truck_daf_xf_euro6",           "daf_xf_euro6" },
    { "truck_iveco",                  "iveco" },
    { "truck_iveco_h",                "iveco_h" },
    { "truck_iveco_sway",             "iveco_sway" },
    { "truck_man",                    "man" },
    { "truck_man_tgx_2020",           "man_tgx_2020" },
    { "truck_man_tgx_euro6",          "man_tgx_euro6" },
    { "truck_mercedes",               "mercedes" },
    { "truck_mercedes_actros_2014",   "mercedes_actros_2014" },
    { "truck_renault_etech_t",        "renault_etech_t" },
    { "truck_renault_m",              "renault_m" },
    { "truck_renault_p",              "renault_p" },
    { "truck_renault_t",              "renault_t" },
    { "truck_scania_r",               "scania_r" },
    { "truck_scania_r_2016",          "scania_r_2016" },
    { "truck_scania_s_2016",          "scania_s_2016" },
    { "truck_scania_s_2024e",         "scania_s_2024e" },
    { "truck_scania_streamline",      "scania_streamline" },
    { "truck_volvo_fh16",             "volvo_fh16" },
    { "truck_volvo_fh16_2012",        "volvo_fh16_2012" },
    { "truck_volvo_fh_2021",          "volvo_fh_2021" },
    { "truck_volvo_fh_2024",          "volvo_fh_2024" },
};

static const char* GetTruckIdForItemKind(const std::string& itemKind)
{
    for (const auto& mapping : TRUCK_ITEM_MAPPINGS)
    {
        if (itemKind == mapping.itemKind)
            return mapping.truckId;
    }

    return nullptr;
}

static bool IsKnownTruckId(const std::string& truckId)
{
    for (const auto& mapping : TRUCK_ITEM_MAPPINGS)
    {
        if (truckId == mapping.truckId)
            return true;
    }

    return false;
}

// Return the skill-state index associated with an Archipelago item kind.
// Array order matches the six objects observed in the skill-screen collection:
// Long Distance, High Value, Fragile, Just-in-Time, Eco Driving, ADR.
static int GetSkillIndexForItemKind(const std::string& itemKind)
{
    static constexpr const char* SKILL_ITEM_KINDS[] = {
        "skill_long_distance",
        "skill_high_value",
        "skill_fragile",
        "skill_just_in_time",
        "skill_eco_driving",
        "skill_adr"
    };

    for (int i = 0; i < 6; ++i)
    {
        if (itemKind == SKILL_ITEM_KINDS[i])
            return i;
    }

    return -1;
}

// ============================================================
// ETS2 BASE-GAME CITY MAPPING
// ============================================================

// Doit rester dans le même ordre que BASE_GAME_CITIES dans
// worlds/ets2/cities.py. Les noms de Locations AP sont construits avec
// le préfixe "City Discovered: ".
static constexpr const char* BASE_GAME_CITIES[] =
{
    // Austria
    "Graz",
    "Innsbruck",
    "Klagenfurt am Wörthersee",
    "Linz",
    "Salzburg",
    "Wien",
    // Belgium
    "Antwerpen",
    "Brussel",
    "Liège",
    // Czech Republic
    "Brno",
    "Praha",
    // France
    "Calais",
    "Dijon",
    "Lille",
    "Lyon",
    "Metz",
    "Paris",
    "Reims",
    "Strasbourg",
    // Germany
    "Berlin",
    "Bremen",
    "Dortmund",
    "Dresden",
    "Duisburg",
    "Düsseldorf",
    "Erfurt",
    "Frankfurt am Main",
    "Hamburg",
    "Hannover",
    "Kassel",
    "Kiel",
    "Köln",
    "Leipzig",
    "Magdeburg",
    "Mannheim",
    "München",
    "Nürnberg",
    "Osnabrück",
    "Rostock",
    "Stuttgart",
    "Travemünde",
    // Italy
    "Milano",
    "Torino",
    "Trieste",
    "Venezia",
    "Verona",
    // Luxembourg
    "Luxembourg",
    // Netherlands
    "Amsterdam",
    "Eindhoven",
    "Groningen",
    "Rotterdam",
    // Poland
    "Poznań",
    "Szczecin",
    "Wrocław",
    // Slovakia
    "Bratislava",
    // Switzerland
    "Bern",
    "Genève",
    "Zürich",
    // United Kingdom
    "Aberdeen",
    "Birmingham",
    "Cambridge",
    "Cardiff",
    "Carlisle",
    "Dover",
    "Edinburgh",
    "Felixstowe",
    "Glasgow",
    "Grimsby",
    "Liverpool",
    "London",
    "Manchester",
    "Newcastle upon Tyne",
    "Plymouth",
    "Sheffield",
    "Southampton",
    "Swansea"
};

static constexpr size_t BASE_GAME_CITY_COUNT =
sizeof(BASE_GAME_CITIES) / sizeof(BASE_GAME_CITIES[0]);

// Normalise les noms retournés par Game World. Certaines versions du jeu
// renvoient des tokens localisables comme @@dortmund@@ au lieu de Dortmund.
static void ReplaceAll(std::string& value, const std::string& from, const std::string& to)
{
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = value.find(from, pos)) != std::string::npos)
    {
        value.replace(pos, from.size(), to);
        pos += to.size();
    }
}

static std::string NormalizeCityKey(const std::string& value)
{
    std::string key = value;
    if (key.size() >= 4 && key.compare(0, 2, "@@") == 0 &&
        key.compare(key.size() - 2, 2, "@@") == 0)
    {
        key = key.substr(2, key.size() - 4);
    }

    // Unicode UTF-8 -> translittération stable pour les villes accentuées.
    const std::pair<const char*, const char*> replacements[] = {
        // German umlauts keep their conventional transliteration so that
        // both "München" and "Muenchen" resolve to the same city key.
        { "\xC3\xA4", "ae" },{ "\xC3\x84", "ae" },
        { "\xC3\xB6", "oe" },{ "\xC3\x96", "oe" },
        { "\xC3\xBC", "ue" },{ "\xC3\x9C", "ue" },
        { "\xC3\x9F", "ss" },
        // Accented Latin characters used by European city names.
        { "\xC3\xA0", "a" },{ "\xC3\x80", "a" },
        { "\xC3\xA1", "a" },{ "\xC3\x81", "a" },
        { "\xC3\xA2", "a" },{ "\xC3\x82", "a" },
        { "\xC3\xA3", "a" },{ "\xC3\x83", "a" },
        { "\xC3\xA5", "a" },{ "\xC3\x85", "a" },
        { "\xC3\xA7", "c" },{ "\xC3\x87", "c" },
        { "\xC3\xA8", "e" },{ "\xC3\x88", "e" },
        { "\xC3\xA9", "e" },{ "\xC3\x89", "e" },
        { "\xC3\xAA", "e" },{ "\xC3\x8A", "e" },
        { "\xC3\xAB", "e" },{ "\xC3\x8B", "e" },
        { "\xC3\xAC", "i" },{ "\xC3\x8C", "i" },
        { "\xC3\xAD", "i" },{ "\xC3\x8D", "i" },
        { "\xC3\xAE", "i" },{ "\xC3\x8E", "i" },
        { "\xC3\xAF", "i" },{ "\xC3\x8F", "i" },
        { "\xC3\xB1", "n" },{ "\xC3\x91", "n" },
        { "\xC3\xB2", "o" },{ "\xC3\x92", "o" },
        { "\xC3\xB3", "o" },{ "\xC3\x93", "o" },
        { "\xC3\xB4", "o" },{ "\xC3\x94", "o" },
        { "\xC3\xB5", "o" },{ "\xC3\x95", "o" },
        { "\xC3\xB9", "u" },{ "\xC3\x99", "u" },
        { "\xC3\xBA", "u" },{ "\xC3\x9A", "u" },
        { "\xC3\xBB", "u" },{ "\xC3\x9B", "u" },
        { "\xC3\xBD", "y" },{ "\xC3\x9D", "y" },
        // Polish and Czech/Slovak letters.
        { "\xC4\x85", "a" },{ "\xC4\x84", "a" },
        { "\xC4\x87", "c" },{ "\xC4\x86", "c" },
        { "\xC4\x8D", "c" },{ "\xC4\x8C", "c" },
        { "\xC4\x99", "e" },{ "\xC4\x98", "e" },
        { "\xC4\x9B", "e" },{ "\xC4\x9A", "e" },
        { "\xC5\x82", "l" },{ "\xC5\x81", "l" },
        { "\xC5\x84", "n" },{ "\xC5\x83", "n" },
        { "\xC5\x9B", "s" },{ "\xC5\x9A", "s" },
        { "\xC5\xA1", "s" },{ "\xC5\xA0", "s" },
        { "\xC5\xBA", "z" },{ "\xC5\xBB", "z" },
        { "\xC5\xBC", "z" },{ "\xC5\xBD", "z" },
        { "\xC5\xBE", "z" },
        { "\xC5\x99", "r" },{ "\xC5\x98", "r" },
        { "\xC5\xAF", "u" },{ "\xC5\xAE", "u" },
        { "\xC5\xA5", "t" },{ "\xC5\xA4", "t" }
    };
    for (const auto& pair : replacements)
        ReplaceAll(key, pair.first, pair.second);

    std::string normalized;
    normalized.reserve(key.size());
    bool pendingSpace = false;
    for (unsigned char ch : key)
    {
        if (ch == '-' || ch == '_' || ch == '/' || ch == '.' || std::isspace(ch))
        {
            pendingSpace = !normalized.empty();
            continue;
        }
        if (pendingSpace)
        {
            normalized.push_back(' ');
            pendingSpace = false;
        }
        normalized.push_back(static_cast<char>(std::tolower(ch)));
    }

    // Quelques identifiants internes SCS utilisent une orthographe simplifiée.
    if (normalized == "dusseldorf") normalized = "duesseldorf";
    else if (normalized == "koln") normalized = "koeln";
    else if (normalized == "munchen") normalized = "muenchen";
    else if (normalized == "nurnberg") normalized = "nuernberg";
    else if (normalized == "osnabruck") normalized = "osnabrueck"; // token SCS @@osnabruck@@ -> Osnabrück
    else if (normalized == "zurich") normalized = "zuerich";
    // Noms internes SCS parfois plus courts que le nom de Location AP.
    else if (normalized == "klagenfurt") normalized = "klagenfurt am worthersee";
    else if (normalized == "frankfurt") normalized = "frankfurt am main";
    else if (normalized == "newcastle") normalized = "newcastle upon tyne";
    else if (normalized == "brussels") normalized = "brussel";

    return normalized;
}

// Some SCS city identifiers use an English or local-language exonym instead
// of the spelling used by the Archipelago World. The @@token@@ wrapper is
// removed by NormalizeCityKey, then these aliases map the resulting key back
// to the canonical World city. The canonical BASE_GAME_CITIES array and its
// order are deliberately left unchanged because its index is used in AP IDs.
struct CityNameAlias
{
    const char* alias;
    const char* canonical;
};

static constexpr CityNameAlias CITY_NAME_ALIASES[] =
{
    // Austria
    { "vienna", "Wien" },
    { "vienne", "Wien" },
    { "viden", "Wien" },
    { "wieden", "Wien" },
    // Belgium
    { "antwerp", "Antwerpen" },
    { "anvers", "Antwerpen" },
    { "anversa", "Antwerpen" },
    { "brussels", "Brussel" },
    { "bruxelles", "Brussel" },
    { "bruessel", "Brussel" },
    // Czech Republic
    { "prague", "Praha" },
    { "prag", "Praha" },
    { "praga", "Praha" },
    { "brunn", "Brno" },
    // France / Germany and German exonyms
    { "francfort", "Frankfurt am Main" },
    { "francoforte", "Frankfurt am Main" },
    { "frankfurt main", "Frankfurt am Main" },
    { "cologne", "Köln" },
    { "colonia", "Köln" },
    { "hanover", "Hannover" },
    { "koeln", "Köln" },
    { "munich", "München" },
    { "nuremberg", "Nürnberg" },
    { "nuernberg", "Nürnberg" },
    { "travemunde", "Travemünde" },
    { "strassburg", "Strasbourg" },
    // Italy
    { "milan", "Milano" },
    { "mailand", "Milano" },
    { "turin", "Torino" },
    { "venice", "Venezia" },
    { "venise", "Venezia" },
    { "venedig", "Venezia" },
    // Luxembourg
    { "luxemburg", "Luxembourg" },
    // Poland
    { "posen", "Poznań" },
    { "breslau", "Wrocław" },
    { "stettin", "Szczecin" },
    // Slovakia
    { "pressburg", "Bratislava" },
    // Switzerland
    { "geneva", "Genève" },
    { "genf", "Genève" },
    { "ginevra", "Genève" },
    { "zurigo", "Zürich" },
    // United Kingdom
    { "edimbourg", "Edinburgh" },
    { "londres", "London" }
};

static int FindBaseGameCityIndex(const std::string& gameCityName)
{
    const std::string key = NormalizeCityKey(gameCityName);

    // First pass: exact canonical spelling, including ordinary @@city@@ tokens.
    for (size_t i = 0; i < BASE_GAME_CITY_COUNT; ++i)
    {
        if (NormalizeCityKey(BASE_GAME_CITIES[i]) == key)
            return static_cast<int>(i);
    }

    // Second pass: known SCS/local-language aliases. Resolve the alias to a
    // canonical World name, then return that city's stable array index.
    for (const auto& alias : CITY_NAME_ALIASES)
    {
        if (NormalizeCityKey(alias.alias) != key)
            continue;

        for (size_t i = 0; i < BASE_GAME_CITY_COUNT; ++i)
        {
            if (std::strcmp(BASE_GAME_CITIES[i], alias.canonical) == 0)
                return static_cast<int>(i);
        }
    }

    return -1;
}

static const char* GetCanonicalBaseGameCity(const std::string& gameCityName)
{
    const int index = FindBaseGameCityIndex(gameCityName);
    return index < 0 ? nullptr : BASE_GAME_CITIES[static_cast<size_t>(index)];
}

static std::string ReadCityName(uint32_t cityIndex)
{
    if (!g_gameWorldAPI)
        return {};

    char buffer[256]{};
    if (g_gameWorldAPI->GW_GetCityNameLocalized)
    {
        const int localizedResult = g_gameWorldAPI->GW_GetCityNameLocalized(
            cityIndex, buffer, static_cast<uint32_t>(sizeof(buffer)));
        buffer[sizeof(buffer) - 1] = '\0';
        if (localizedResult >= 0 && buffer[0] != '\0')
            return std::string(buffer);
    }

    std::memset(buffer, 0, sizeof(buffer));
    const int result = g_gameWorldAPI->GW_GetCityName(
        cityIndex, buffer, static_cast<uint32_t>(sizeof(buffer)));
    buffer[sizeof(buffer) - 1] = '\0';
    if (result >= 0 && buffer[0] != '\0')
        return std::string(buffer);

    char fallback[48]{};
    std::snprintf(fallback, sizeof(fallback), "city_index_%u", cityIndex);
    return std::string(fallback);
}

static void OnTruckData(const SPF_TruckData* truckData, void* /*userData*/)
{
    if (!truckData)
        return;

    const double x = static_cast<double>(truckData->world_placement.position.x);
    const double z = static_cast<double>(truckData->world_placement.position.z);
    if (!std::isfinite(x) || !std::isfinite(z))
        return;

    g_truckX.store(x, std::memory_order_relaxed);
    g_truckZ.store(z, std::memory_order_relaxed);
    g_hasTruckPosition.store(true, std::memory_order_release);
}

static bool RefreshCityCache()
{
    if (!g_gameWorldAPI || !g_gameWorldAPI->GW_IsReady || !g_gameWorldAPI->GW_IsReady())
        return false;

    if (!g_gameWorldAPI->GW_GetCityCount || !g_gameWorldAPI->GW_GetCityName ||
        !g_gameWorldAPI->GW_GetCityUid || !g_gameWorldAPI->GW_GetCityPosition)
    {
        LogMessage(SPF_LOG_ERROR, "[CITY] Game World API is missing required city getters");
        return false;
    }

    const uint32_t count = g_gameWorldAPI->GW_GetCityCount();
    if (count == 0)
        return false;

    std::vector<CityProximityInfo> refreshed;
    refreshed.reserve(count);
    uint32_t positioned = 0;
    uint32_t mapped = 0;

    for (uint32_t index = 0; index < count; ++index)
    {
        CityProximityInfo city{};
        city.index = index;
        city.uid = g_gameWorldAPI->GW_GetCityUid(index);
        city.rawName = ReadCityName(index);

        if (const char* canonical = GetCanonicalBaseGameCity(city.rawName))
        {
            city.canonicalName = canonical;
            city.supportedByWorld = true;
            ++mapped;

            if (NormalizeCityKey(city.rawName) != NormalizeCityKey(city.canonicalName))
            {
                char aliasLog[320]{};
                std::snprintf(
                    aliasLog,
                    sizeof(aliasLog),
                    "[CITY MAP] Alias resolved | token='%s' | canonical='%s'",
                    city.rawName.c_str(),
                    city.canonicalName.c_str()
                );
                LogMessage(SPF_LOG_INFO, aliasLog);
            }
        }

        float x = 0.0f, y = 0.0f, z = 0.0f;
        city.hasPosition = city.uid != 0 && g_gameWorldAPI->GW_GetCityPosition(
            city.uid, &x, &y, &z);
        if (city.hasPosition && std::isfinite(x) && std::isfinite(z))
        {
            city.x = static_cast<double>(x);
            city.z = static_cast<double>(z);
            ++positioned;
        }
        else
        {
            city.hasPosition = false;
        }

        refreshed.push_back(std::move(city));
    }

    g_cities = std::move(refreshed);
    g_cityCacheReady = !g_cities.empty();

    char summary[256]{};
    std::snprintf(summary, sizeof(summary),
        "[CITY] Game World cache ready | cities=%u | positioned=%u | mapped-to-AP=%u | radius=%.0f m",
        static_cast<unsigned>(g_cities.size()), positioned, mapped,
        g_cityDiscoveryRadiusMeters.load(std::memory_order_relaxed));
    LogMessage(SPF_LOG_INFO, summary);

    for (const auto& city : g_cities)
    {
        if (city.hasPosition && city.supportedByWorld)
        {
            char line[320]{};
            std::snprintf(line, sizeof(line),
                "[CITY DATA] %s | center=(%.1f, %.1f) | uid=%u",
                city.canonicalName.c_str(), city.x, city.z, city.uid);
            LogMessage(SPF_LOG_INFO, line);
        }
    }

    return g_cityCacheReady;
}

static bool IsCityAlreadyDiscovered(const std::string& canonicalCityName)
{
    std::lock_guard<std::mutex> lock(g_progressMutex);
    return g_discoveredCities.find(canonicalCityName) != g_discoveredCities.end();
}

static void ProcessCityProximity()
{
    if (!g_cityCacheReady || !g_gameWorldReady.load() || !g_apSlotReady.load() ||
        !g_hasTruckPosition.load(std::memory_order_acquire))
        return;

    const double truckX = g_truckX.load(std::memory_order_relaxed);
    const double truckZ = g_truckZ.load(std::memory_order_relaxed);
    const double radius = g_cityDiscoveryRadiusMeters.load(std::memory_order_relaxed);
    if (!std::isfinite(radius) || radius <= 0.0)
        return;

    double nearestDistance = (std::numeric_limits<double>::max)();
    const CityProximityInfo* nearestCity = nullptr;

    for (auto& city : g_cities)
    {
        if (!city.hasPosition)
            continue;

        const double dx = truckX - city.x;
        const double dz = truckZ - city.z;
        const double distance = std::sqrt(dx * dx + dz * dz);
        if (!std::isfinite(distance))
            continue;

        if (distance < nearestDistance)
        {
            nearestDistance = distance;
            nearestCity = &city;
        }

        if (city.proximityTriggered || distance > radius)
            continue;

        // Un seul déclenchement local par ville. QueueCityDiscoveryLocationCheck
        // applique en plus la déduplication persistante par session Archipelago.
        city.proximityTriggered = true;

        if (!city.supportedByWorld)
        {
            char line[320]{};
            std::snprintf(line, sizeof(line),
                "[CITY] Within %.0f m of unsupported city token '%s'; no AP location exists in this World",
                radius, city.rawName.c_str());
            LogMessage(SPF_LOG_WARN, line);
            continue;
        }

        if (IsCityAlreadyDiscovered(city.canonicalName))
        {
            char line[320]{};
            std::snprintf(line, sizeof(line),
                "[CITY ALREADY CHECKED] %s | distance=%.1f m | threshold=%.0f m",
                city.canonicalName.c_str(), distance, radius);
            LogMessage(SPF_LOG_INFO, line);
            continue;
        }

        char line[384]{};
        std::snprintf(line, sizeof(line),
            "[CITY DISCOVERED] %s | distance=%.1f m | threshold=%.0f m | detection=proximity",
            city.canonicalName.c_str(), distance, radius);
        LogMessage(SPF_LOG_INFO, line);

        QueueCityDiscoveryLocationCheck(city.canonicalName);
    }

    const auto now = std::chrono::steady_clock::now();
    if (nearestCity && (g_lastCityRangeLog.time_since_epoch().count() == 0 ||
        std::chrono::duration<double>(now - g_lastCityRangeLog).count() >= 3.0))
    {
        g_lastCityRangeLog = now;
        char line[384]{};
        std::snprintf(line, sizeof(line),
            "[CITY NEAREST] %s | distance=%.1f m | discovery_radius=%.0f m",
            nearestCity->supportedByWorld ? nearestCity->canonicalName.c_str() : nearestCity->rawName.c_str(),
            nearestDistance, radius);
        LogMessage(SPF_LOG_INFO, line);
    }
}

using GetSkillCollection_t = void* (__fastcall*)(void*);

static void TraceSkillApplyTargets(void* skillScreen)
{
    if (!skillScreen)
        return;

    // FUN_14111b530 récupère son fournisseur de compétences à +0x1B8.
    uintptr_t provider = *reinterpret_cast<uintptr_t*>(
        reinterpret_cast<uintptr_t>(skillScreen) + 0x1B8
        );

    if (!provider)
        return;

    // Récupération de la vtable du fournisseur.
    uintptr_t providerVtable =
        *reinterpret_cast<uintptr_t*>(provider);

    if (!providerVtable)
        return;

    // Fonction virtuelle située à l'offset +0x08.
    auto getCollection =
        *reinterpret_cast<GetSkillCollection_t*>(
            providerVtable + 0x08
            );

    if (!getCollection)
        return;

    // Récupération de la collection des compétences.
    void* collection = getCollection(
        reinterpret_cast<void*>(provider)
    );

    if (!collection)
        return;

    uintptr_t collectionAddress =
        reinterpret_cast<uintptr_t>(collection);

    // D'après le désassemblage :
    // collection + 0x08 = tableau des objets
    // collection + 0x10 = nombre d'éléments
    auto** items = *reinterpret_cast<void***>(
        collectionAddress + 0x08
        );

    uint64_t count = *reinterpret_cast<uint64_t*>(
        collectionAddress + 0x10
        );

    if (!items || count > 128)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[SKILL TRACE] Invalid collection"
        );
        return;
    }

    uintptr_t gameBase =
        reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));

    char buffer[512]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL TRACE] Collection found | Count=%llu",
        static_cast<unsigned long long>(count)
    );

    LogMessage(SPF_LOG_INFO, buffer);

    for (uint64_t i = 0; i < count; ++i)
    {
        if (!items[i])
            continue;

        // Vtable de l'objet compétence.
        uintptr_t skillVtable =
            *reinterpret_cast<uintptr_t*>(items[i]);

        if (!skillVtable)
            continue;

        // Fonction virtuelle à l'offset +0x68.
        uintptr_t target =
            *reinterpret_cast<uintptr_t*>(skillVtable + 0x68);

        uintptr_t ghidraAddress = 0;

        if (target >= gameBase)
        {
            ghidraAddress =
                0x140000000ULL + (target - gameBase);
        }

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL TRACE] Item=%llu | Object=%p | VTable=0x%llX | Target=0x%llX | Ghidra=0x%llX",
            static_cast<unsigned long long>(i),
            items[i],
            static_cast<unsigned long long>(skillVtable),
            static_cast<unsigned long long>(target),
            static_cast<unsigned long long>(ghidraAddress)
        );

        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static bool IsReadableRange(uintptr_t address, size_t size)
{
    if (!address || size == 0)
        return false;

    MEMORY_BASIC_INFORMATION mbi{};

    if (VirtualQuery(
        reinterpret_cast<LPCVOID>(address),
        &mbi,
        sizeof(mbi)) != sizeof(mbi))
    {
        return false;
    }

    if (mbi.State != MEM_COMMIT)
        return false;

    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        return false;

    const DWORD protection = mbi.Protect & 0xFF;

    if (protection != PAGE_READONLY &&
        protection != PAGE_READWRITE &&
        protection != PAGE_WRITECOPY &&
        protection != PAGE_EXECUTE_READ &&
        protection != PAGE_EXECUTE_READWRITE &&
        protection != PAGE_EXECUTE_WRITECOPY)
    {
        return false;
    }

    const uintptr_t regionStart =
        reinterpret_cast<uintptr_t>(mbi.BaseAddress);

    const uintptr_t regionEnd =
        regionStart + mbi.RegionSize;

    if (address < regionStart || address > regionEnd)
        return false;

    return size <= regionEnd - address;
}

static bool IsExecutableAddress(uintptr_t address)
{
    if (!address)
        return false;

    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(
        reinterpret_cast<LPCVOID>(address),
        &mbi,
        sizeof(mbi)) != sizeof(mbi))
    {
        return false;
    }

    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        return false;

    const DWORD protection = mbi.Protect & 0xFF;
    return protection == PAGE_EXECUTE ||
        protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE ||
        protection == PAGE_EXECUTE_WRITECOPY;
}


static void TraceSkillStateGetters()
{
    const uintptr_t gameBase =
        reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));

    // DAT_1430acaa0 - base Ghidra 0x140000000
    constexpr uintptr_t GLOBAL_SKILL_STATE_RVA = 0x030ACAA0;

    const uintptr_t globalAddress =
        gameBase + GLOBAL_SKILL_STATE_RVA;

    if (!IsReadableRange(globalAddress, sizeof(uintptr_t)))
    {
        LogMessage(SPF_LOG_WARN,
            "[SKILL GETTERS] Global address is not readable");
        return;
    }

    const uintptr_t state =
        *reinterpret_cast<const uintptr_t*>(globalAddress);

    if (!state)
    {
        LogMessage(SPF_LOG_WARN,
            "[SKILL GETTERS] Global state is null");
        return;
    }

    char buffer[512]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL GETTERS] State=%p",
        reinterpret_cast<void*>(state));

    LogMessage(SPF_LOG_INFO, buffer);

    // Les deux ensembles sont situés dans la structure principale.
    const uintptr_t groupOffsets[] = { 0x7B8, 0x7C0 };

    for (int groupIndex = 0; groupIndex < 2; ++groupIndex)
    {
        const uintptr_t groupPointerAddress =
            state + groupOffsets[groupIndex];

        if (!IsReadableRange(
            groupPointerAddress, sizeof(uintptr_t)))
        {
            continue;
        }

        const uintptr_t group =
            *reinterpret_cast<const uintptr_t*>(groupPointerAddress);

        if (!group)
            continue;

        for (int i = 0; i < 6; ++i)
        {
            // Les six objets sont espacés de 0x18 octets.
            const uintptr_t object =
                group + 0x10 + (i * 0x18);

            if (!IsReadableRange(object, sizeof(uintptr_t)))
                continue;

            const uintptr_t vtable =
                *reinterpret_cast<const uintptr_t*>(object);

            if (!vtable ||
                !IsReadableRange(vtable + 0x10, sizeof(uintptr_t)))
            {
                continue;
            }

            // Méthode virtuelle à l'offset +0x10.
            const uintptr_t getter =
                *reinterpret_cast<const uintptr_t*>(vtable + 0x10);

            uintptr_t ghidraAddress = 0;

            if (getter >= gameBase)
            {
                ghidraAddress =
                    0x140000000ULL + (getter - gameBase);
            }

            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL GETTERS] Group=%d | Item=%d | Object=0x%llX | VTable=0x%llX | Getter=0x%llX | Ghidra=0x%llX",
                groupIndex,
                i,
                static_cast<unsigned long long>(object),
                static_cast<unsigned long long>(vtable),
                static_cast<unsigned long long>(getter),
                static_cast<unsigned long long>(ghidraAddress)
            );

            LogMessage(SPF_LOG_INFO, buffer);
        }
    }
}

// ============================================================
// ARCHIPELAGO PERSISTENCE
// ============================================================

// L'état est stocké hors du dossier du jeu et du dépôt Archipelago.
// Chaque session/seed possède son propre fichier.
static std::filesystem::path GetPluginStateDirectory()
{
    const char* localAppData = std::getenv("LOCALAPPDATA");

    if (localAppData && *localAppData)
    {
        return std::filesystem::path(localAppData)
            / "Archipelago"
            / "ETS2Archipelago";
    }

    return std::filesystem::current_path()
        / "ETS2Archipelago";
}

static bool IsSafeSessionId(const std::string& sessionId)
{
    if (sessionId.empty() || sessionId.size() > 128)
        return false;

    for (unsigned char ch : sessionId)
    {
        if (!std::isalnum(ch) && ch != '-' && ch != '_')
            return false;
    }

    return true;
}

static std::filesystem::path GetPluginStatePath(
    const std::string& sessionId
)
{
    return GetPluginStateDirectory()
        / ("plugin_state_" + sessionId + ".ini");
}

static bool WriteTextFileAtomically(
    const std::filesystem::path& destination,
    const std::string& content
)
{
    try
    {
        std::filesystem::create_directories(destination.parent_path());

        std::filesystem::path temporary = destination;
        temporary += ".tmp";

        {
            std::ofstream output(
                temporary,
                std::ios::binary | std::ios::trunc
            );

            if (!output)
                return false;

            output.write(
                content.data(),
                static_cast<std::streamsize>(content.size())
            );

            output.flush();

            if (!output.good())
                return false;
        }

        // MoveFileEx remplace aussi le fichier existant sous Windows.
        if (!MoveFileExW(
            temporary.c_str(),
            destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH
        ))
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return false;
        }

        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

// Appelée avec g_progressMutex déjà verrouillé.
// Elle prend ensuite g_locationCheckMutex : aucun autre chemin du plugin
// ne conserve g_locationCheckMutex pendant qu'il demande g_progressMutex.
static bool SavePluginStateLocked()
{
    // Tant qu'aucun slot AP n'est identifié, il n'y a pas de fichier de session
    // à mettre à jour. La file reste en mémoire et sera sauvegardée après welcome.
    if (g_activeSessionId.empty())
        return true;

    if (!IsSafeSessionId(g_activeSessionId))
        return false;

    std::ostringstream output;

    output << "version=6\n";
    output << "session_id=" << g_activeSessionId << "\n";
    output << "next_item_index=" << g_nextItemIndex << "\n";
    output << "permanent_quick_jobs=" << g_permanentQuickJobs << "\n";
    output << "temporary_quick_jobs=" << g_temporaryQuickJobsAvailable << "\n";
    output << "delivery_check_counter=" << g_deliveryCheckCounter << "\n";
    output << "highest_level_check_queued=" << g_highestLevelCheckQueued << "\n";
    for (size_t i = 0; i < 6; ++i)
    {
        output << SKILL_STATE_KEYS[i] << "=" << g_skillUpgradeCounts[i] << "\n";
        output << "skill_base_" << i << "=" << g_skillBaseValues[i] << "\n";
    }
    output << "skill_base_initialized=" << (g_skillBaseValuesInitialized ? 1 : 0) << "\n";

    // Les checks de villes déjà attribués ne doivent pas être renvoyés
    // après un redémarrage du jeu ou du plugin.
    for (const auto& cityName : g_discoveredCities)
        output << "discovered_city=" << cityName << "\n";

    for (const auto& cityName : g_deliveryCities)
        output << "delivery_city=" << cityName << "\n";

    // Les récompenses camion sont protégées par g_progressMutex,
    // déjà verrouillé par SavePluginStateLocked().
    for (const auto& truckId : g_pendingTruckRewards)
        output << "pending_truck=" << truckId << "\n";

    {
        std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);

        for (const auto& check : g_pendingLocationChecks)
        {
            // Les noms utilisés ici sont les noms de Locations du World de test.
            // Le séparateur "|" est interdit dans les event IDs et noms de Location.
            output << "pending_location="
                << check.eventId << "|"
                << check.locationName << "\n";
        }
    }

    const auto statePath = GetPluginStatePath(g_activeSessionId);

    if (!WriteTextFileAtomically(statePath, output.str()))
        return false;

    const auto lastSessionPath =
        GetPluginStateDirectory() / "last_session.txt";

    return WriteTextFileAtomically(lastSessionPath, g_activeSessionId + "\n");
}

static bool SavePluginState()
{
    std::lock_guard<std::mutex> progressLock(g_progressMutex);
    return SavePluginStateLocked();
}

static bool LoadPluginStateForSession(const std::string& sessionId)
{
    if (!IsSafeSessionId(sessionId))
        return false;

    bool hadPreviousSession = false;
    std::string previousSessionId;
    uint64_t runtimeDeliveryCounter = 0;
    uint64_t runtimeHighestLevelCheckQueued = 0;
    std::set<std::string> runtimeDiscoveredCities;
    std::set<std::string> runtimeDeliveryCities;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        if (g_activeSessionId == sessionId)
            return true;

        hadPreviousSession = !g_activeSessionId.empty();
        previousSessionId = g_activeSessionId;
        runtimeDeliveryCounter = g_deliveryCheckCounter;
        runtimeHighestLevelCheckQueued = g_highestLevelCheckQueued;
        runtimeDiscoveredCities = g_discoveredCities;
        runtimeDeliveryCities = g_deliveryCities;
    }

    uint64_t nextItemIndex = 0;
    int64_t permanentQuickJobs = 0;
    int64_t temporaryQuickJobs = 0;
    uint64_t deliveryCounter = 0;
    uint64_t highestLevelCheckQueued = 0;
    uint32_t skillUpgradeCounts[6]{};
    uint32_t skillBaseValues[6]{};
    bool skillBaseValuesInitialized = false;

    std::deque<std::string> pendingTruckRewards;
    std::deque<PendingLocationCheck> pendingChecks;
    std::set<std::string> discoveredCities;
    std::set<std::string> deliveryCities;

    const auto statePath = GetPluginStatePath(sessionId);
    std::error_code existsError;
    const bool stateFileExists =
        std::filesystem::exists(statePath, existsError);

    if (existsError)
        return false;

    {
        char buffer[640]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP STATE] Switching session | previous=%s | requested=%s | previousSessionLoaded=%s | stateFileExists=%s",
            previousSessionId.empty() ? "none" : previousSessionId.c_str(),
            sessionId.c_str(),
            hadPreviousSession ? "yes" : "no",
            stateFileExists ? "yes" : "no"
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    // Si le plugin s'est connecté à Python avant que le slot AP ne soit
    // authentifié, des checks ont pu être générés sans session_id. Lors de
    // la première identification de session, ne pas perdre ce compteur ni
    // les checks encore en attente.
    if (!stateFileExists && !hadPreviousSession)
    {
        deliveryCounter = runtimeDeliveryCounter;
        highestLevelCheckQueued = runtimeHighestLevelCheckQueued;
        discoveredCities = runtimeDiscoveredCities;
        deliveryCities = runtimeDeliveryCities;

        std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);
        pendingChecks = g_pendingLocationChecks;
    }

    std::string storedSessionId;
    std::ifstream input(statePath, std::ios::binary);

    if (input)
    {
        std::string line;

        while (std::getline(input, line))
        {
            const size_t equals = line.find('=');

            if (equals == std::string::npos)
                continue;

            const std::string key = line.substr(0, equals);
            const std::string value = line.substr(equals + 1);

            try
            {
                if (key == "session_id")
                    storedSessionId = value;
                else if (key == "next_item_index")
                    nextItemIndex = std::stoull(value);
                else if (key == "permanent_quick_jobs")
                    permanentQuickJobs = std::stoll(value);
                else if (key == "temporary_quick_jobs")
                    temporaryQuickJobs = std::stoll(value);
                else if (key == "delivery_check_counter")
                    deliveryCounter = std::stoull(value);
                else if (key == "highest_level_check_queued")
                    highestLevelCheckQueued = std::stoull(value);
                else if (key == SKILL_STATE_KEYS[0])
                    skillUpgradeCounts[0] = static_cast<uint32_t>((std::min<uint64_t>)(std::stoull(value), MAX_SKILL_UPGRADES_PER_CATEGORY));
                else if (key == SKILL_STATE_KEYS[1])
                    skillUpgradeCounts[1] = static_cast<uint32_t>((std::min<uint64_t>)(std::stoull(value), MAX_SKILL_UPGRADES_PER_CATEGORY));
                else if (key == SKILL_STATE_KEYS[2])
                    skillUpgradeCounts[2] = static_cast<uint32_t>((std::min<uint64_t>)(std::stoull(value), MAX_SKILL_UPGRADES_PER_CATEGORY));
                else if (key == SKILL_STATE_KEYS[3])
                    skillUpgradeCounts[3] = static_cast<uint32_t>((std::min<uint64_t>)(std::stoull(value), MAX_SKILL_UPGRADES_PER_CATEGORY));
                else if (key == SKILL_STATE_KEYS[4])
                    skillUpgradeCounts[4] = static_cast<uint32_t>((std::min<uint64_t>)(std::stoull(value), MAX_SKILL_UPGRADES_PER_CATEGORY));
                else if (key == SKILL_STATE_KEYS[5])
                    skillUpgradeCounts[5] = static_cast<uint32_t>((std::min<uint64_t>)(std::stoull(value), MAX_SKILL_UPGRADES_PER_CATEGORY));
                else if (key == "skill_base_initialized")
                    skillBaseValuesInitialized = (std::stoull(value) != 0);
                else if (key == "skill_base_0")
                    skillBaseValues[0] = static_cast<uint32_t>(std::stoull(value));
                else if (key == "skill_base_1")
                    skillBaseValues[1] = static_cast<uint32_t>(std::stoull(value));
                else if (key == "skill_base_2")
                    skillBaseValues[2] = static_cast<uint32_t>(std::stoull(value));
                else if (key == "skill_base_3")
                    skillBaseValues[3] = static_cast<uint32_t>(std::stoull(value));
                else if (key == "skill_base_4")
                    skillBaseValues[4] = static_cast<uint32_t>(std::stoull(value));
                else if (key == "skill_base_5")
                    skillBaseValues[5] = static_cast<uint32_t>(std::stoull(value));
                else if (key == "discovered_city")
                {
                    // Ne conserver que les villes reconnues par la liste du World.
                    if (const char* canonical = GetCanonicalBaseGameCity(value))
                        discoveredCities.insert(canonical);
                }
                else if (key == "delivery_city")
                {
                    if (const char* canonical = GetCanonicalBaseGameCity(value))
                        deliveryCities.insert(canonical);
                }
                else if (key == "pending_truck")
                {
                    // Ne charger que des identifiants explicitement autorisés.
                    if (IsKnownTruckId(value))
                        pendingTruckRewards.push_back(value);
                }
                else if (key == "pending_location")
                {
                    const size_t separator = value.find('|');

                    if (separator == std::string::npos)
                        continue;

                    const std::string eventId = value.substr(0, separator);
                    const std::string locationName = value.substr(separator + 1);

                    if (eventId.empty() || locationName.empty())
                        continue;

                    const std::string jsonLine =
                        "{\"type\":\"location_check\","
                        "\"event_id\":\"" + eventId + "\","
                        "\"location_name\":\"" + locationName + "\"}\n";

                    pendingChecks.push_back({
                        eventId,
                        locationName,
                        jsonLine,
                        std::chrono::steady_clock::now()
                        });
                }
            }
            catch (const std::exception&)
            {
                // Une valeur mal formée est ignorée ; les autres clés restent récupérables.
            }
        }
    }

    if (stateFileExists && !storedSessionId.empty() && storedSessionId != sessionId)
    {
        char buffer[512]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP STATE] Refusing mismatched state file | requested=%s | fileSession=%s",
            sessionId.c_str(),
            storedSessionId.c_str()
        );
        LogMessage(SPF_LOG_ERROR, buffer);
        return false;
    }

    if (stateFileExists && storedSessionId.empty())
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP STATE] Existing state file has no session_id field; accepting legacy state"
        );
    }

    if (permanentQuickJobs < 0)
        permanentQuickJobs = 0;
    if (temporaryQuickJobs < 0)
        temporaryQuickJobs = 0;

    size_t pendingCount = 0;

    {
        // Même ordre de verrouillage que QueueCityDiscoveryLocationCheck:
        // progress puis location. Cela évite de perdre un événement de ville
        // traité par OnUpdate pendant la restauration de la session.
        std::lock_guard<std::mutex> progressLock(g_progressMutex);

        if (!stateFileExists && !hadPreviousSession)
        {
            // Preserve runtime progress that may have arrived while the new
            // Archipelago session state was being initialized.
            discoveredCities.insert(
                g_discoveredCities.begin(),
                g_discoveredCities.end()
            );
            deliveryCities.insert(
                g_deliveryCities.begin(),
                g_deliveryCities.end()
            );
            highestLevelCheckQueued = (std::max)(
                highestLevelCheckQueued,
                g_highestLevelCheckQueued
                );
        }

        g_activeSessionId = sessionId;
        g_nextItemIndex = nextItemIndex;
        g_permanentQuickJobs = permanentQuickJobs;
        g_temporaryQuickJobsAvailable = temporaryQuickJobs;
        g_deliveryCheckCounter = deliveryCounter;
        g_highestLevelCheckQueued = (std::min<uint64_t>)(highestLevelCheckQueued, MAX_LEVEL_LOCATIONS);
        for (size_t i = 0; i < 6; ++i)
        {
            g_skillUpgradeCounts[i] = skillUpgradeCounts[i];
            g_skillBaseValues[i] = skillBaseValues[i];
        }
        g_skillBaseValuesInitialized = skillBaseValuesInitialized;
        g_skillRefreshRequested.store(true, std::memory_order_release);
        g_pendingTruckRewards = std::move(pendingTruckRewards);
        g_discoveredCities = std::move(discoveredCities);
        g_deliveryCities = std::move(deliveryCities);

        const size_t requiredGoalCityCount = g_requiredDeliveryCities.size();
        const size_t completedGoalCityCount = CountCompletedRequiredDeliveryCitiesLocked();
        const bool requiredGoalCitiesReady =
            g_deliveryCityGoalCitiesReceived.load(std::memory_order_acquire);
        g_deliveryCityGoalCompletionPending.store(
            requiredGoalCitiesReady && requiredGoalCityCount > 0 &&
            completedGoalCityCount >= requiredGoalCityCount,
            std::memory_order_release
        );

        std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);

        if (!stateFileExists && !hadPreviousSession)
        {
            // Fusionner les checks ajoutés depuis la première copie, sans doublons.
            for (const auto& currentCheck : g_pendingLocationChecks)
            {
                const auto alreadyQueued = std::find_if(
                    pendingChecks.begin(),
                    pendingChecks.end(),
                    [&currentCheck](const PendingLocationCheck& check)
                    {
                        return check.eventId == currentCheck.eventId;
                    }
                );

                if (alreadyQueued == pendingChecks.end())
                    pendingChecks.push_back(currentCheck);
            }
        }

        g_pendingLocationChecks = std::move(pendingChecks);
        pendingCount = g_pendingLocationChecks.size();
    }

    if (hadPreviousSession && previousSessionId != sessionId)
    {
        std::lock_guard<std::mutex> eventLock(g_quickJobEventMutex);
        g_pendingQuickJobSelections.clear();
        g_pendingMissionStarts.clear();
    }

    SetQuickJobsDisplayLimit(
        (std::clamp<int64_t>)(
            permanentQuickJobs + temporaryQuickJobs,
            0,
            MAX_QUICK_JOBS
            )
    );

    char buffer[640];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP STATE] Session restored | session=%s | previous=%s | file=%s | nextItemIndex=%llu | permanent=%lld | temporary=%lld | deliveryCounter=%llu | highestLevelCheck=%llu | pendingChecks=%llu",
        sessionId.c_str(),
        previousSessionId.empty() ? "none" : previousSessionId.c_str(),
        stateFileExists ? "existing" : "new",
        static_cast<unsigned long long>(nextItemIndex),
        static_cast<long long>(permanentQuickJobs),
        static_cast<long long>(temporaryQuickJobs),
        static_cast<unsigned long long>(deliveryCounter),
        static_cast<unsigned long long>(g_highestLevelCheckQueued),
        static_cast<unsigned long long>(pendingCount)
    );

    LogMessage(SPF_LOG_INFO, buffer);

    return true;
}

static void LoadLastPluginSession()
{
    const auto lastSessionPath =
        GetPluginStateDirectory() / "last_session.txt";

    std::ifstream input(lastSessionPath, std::ios::binary);

    if (!input)
        return;

    std::string sessionId;
    std::getline(input, sessionId);

    if (!sessionId.empty())
        LoadPluginStateForSession(sessionId);
}

// ============================================================
// QUEUE DELIVERY LOCATION CHECK
// ============================================================


static void QueueDeliveryLocationCheck()
{
    uint64_t deliveryNumber = 0;
    std::string activeSessionId;
    bool sessionReady = false;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        activeSessionId = g_activeSessionId;
        sessionReady =
            !g_activeSessionId.empty() &&
            g_apSlotEverConnected.load(std::memory_order_acquire);

        // Do not attribute deliveries made before this process has authenticated
        // an Archipelago slot to the previous seed restored from last_session.txt.
        // Offline deliveries remain supported after a slot has connected once.
        if (sessionReady)
            deliveryNumber = ++g_deliveryCheckCounter;
    }

    if (!sessionReady)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Delivery ignored because no Archipelago slot has been authenticated in this plugin run"
        );
        return;
    }

    // Nombre de Locations de livraison autorisées par les options YAML.
    const uint64_t configuredCount =
        g_deliveryLocationCount.load(std::memory_order_relaxed);

    // Les livraisons au-delà de la limite ne génèrent aucun check.
    if (deliveryNumber > configuredCount)
    {
        char buffer[256]{};

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP CHECK] Delivery Location limit reached | Delivery=%llu | ConfiguredLocations=%llu",
            static_cast<unsigned long long>(deliveryNumber),
            static_cast<unsigned long long>(configuredCount)
        );

        LogMessage(SPF_LOG_INFO, buffer);

        SavePluginState();
        return;
    }

    // Le nom doit correspondre exactement à locations.py.
    const std::string locationName =
        "Delivery " + std::to_string(deliveryNumber);

    const auto timestamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    const std::string eventId =
        "ets2-delivery-" +
        std::to_string(timestamp) + "-" +
        std::to_string(deliveryNumber);

    const std::string jsonLine =
        "{\"type\":\"location_check\","
        "\"event_id\":\"" + eventId + "\","
        "\"location_name\":\"" + locationName + "\"}\n";

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        g_pendingLocationChecks.push_back({
            eventId,
            locationName,
            jsonLine,
            std::chrono::steady_clock::now()
            });
    }

    if (!SavePluginState())
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP CHECK] Could not persist pending delivery check"
        );
    }

    char buffer[320];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP CHECK] Delivery check queued | Session=%s | Number=%llu | Location=%s | EventID=%s",
        activeSessionId.c_str(),
        static_cast<unsigned long long>(deliveryNumber),
        locationName.c_str(),
        eventId.c_str()
    );

    LogMessage(SPF_LOG_INFO, buffer);
}



// ============================================================
// LEVEL PROGRESSION -> ARCHIPELAGO LOCATION CHECKS
// ============================================================

static void QueueLevelLocationChecks(int32_t reachedLevel)
{
    if (reachedLevel <= 0)
        return;

    const uint64_t configuredCount =
        g_levelLocationCount.load(std::memory_order_relaxed);

    if (configuredCount == 0)
        return;

    const uint64_t targetLevel = (std::min<uint64_t>)(
        static_cast<uint64_t>(reachedLevel),
        configuredCount
        );

    uint64_t firstNewLevel = 0;
    bool saved = true;

    {
        // Lock order matches SavePluginStateLocked and city discovery:
        // progress first, then location queue.
        std::lock_guard<std::mutex> progressLock(g_progressMutex);

        if (targetLevel <= g_highestLevelCheckQueued)
        {
            return;
        }

        firstNewLevel = g_highestLevelCheckQueued + 1;

        {
            std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);

            for (uint64_t level = firstNewLevel; level <= targetLevel; ++level)
            {
                const std::string locationName =
                    "Level Reached: " + std::to_string(level);
                const std::string eventId =
                    "ets2-level-" + std::to_string(level);
                const std::string jsonLine =
                    "{\"type\":\"location_check\","
                    "\"event_id\":\"" + eventId + "\","
                    "\"location_name\":\"" + locationName + "\"}\n";

                g_pendingLocationChecks.push_back({
                    eventId,
                    locationName,
                    jsonLine,
                    std::chrono::steady_clock::now()
                    });
            }
        }

        // The high-water mark and all corresponding pending checks are saved
        // together, so a restart cannot award the same level twice.
        g_highestLevelCheckQueued = targetLevel;
        saved = SavePluginStateLocked();
    }

    for (uint64_t level = firstNewLevel; level <= targetLevel; ++level)
    {
        char buffer[320]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP LEVEL] Level check queued | Level=%llu | Location=Level Reached: %llu | EventID=ets2-level-%llu",
            static_cast<unsigned long long>(level),
            static_cast<unsigned long long>(level),
            static_cast<unsigned long long>(level)
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    if (static_cast<uint64_t>(reachedLevel) > configuredCount)
    {
        char buffer[256]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP LEVEL] Reached level %d exceeds configured Location limit (%llu); checks capped",
            reachedLevel,
            static_cast<unsigned long long>(configuredCount)
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    if (!saved)
    {
        LogMessage(SPF_LOG_ERROR, "[AP LEVEL] Failed to persist level progression checks");
    }
}

// ============================================================
// CITY DISCOVERY - PROXIMITY -> ARCHIPELAGO LOCATION CHECK
// ============================================================

static void QueueCityDiscoveryLocationCheck(const std::string& cityName)
{
    const char* canonicalCity = GetCanonicalBaseGameCity(cityName);

    if (!canonicalCity)
    {
        char buffer[320];
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[CITY] Ignored city not present in the ETS2 base-game AP World: %s",
            cityName.c_str()
        );
        LogMessage(SPF_LOG_WARN, buffer);
        return;
    }

    const int cityIndex = FindBaseGameCityIndex(canonicalCity);
    if (cityIndex < 0)
        return;

    // Ce nom doit correspondre exactement à cities.py / locations.py.
    const std::string locationName =
        std::string("City Discovered: ") + canonicalCity;

    // Event ID déterministe et propre à cette ville dans le World courant.
    // L'index suit le même ordre que BASE_GAME_CITIES dans cities.py.
    const std::string eventId =
        "ets2-city-" + std::to_string(cityIndex);

    const std::string jsonLine =
        "{\"type\":\"location_check\","
        "\"event_id\":\"" + eventId + "\","
        "\"location_name\":\"" + locationName + "\"}\n";

    bool alreadyDiscovered = false;
    bool saved = true;

    {
        // Ordre de verrouillage identique à SavePluginStateLocked:
        // g_progressMutex puis g_locationCheckMutex.
        std::lock_guard<std::mutex> progressLock(g_progressMutex);

        const auto inserted = g_discoveredCities.insert(canonicalCity);
        if (!inserted.second)
        {
            alreadyDiscovered = true;
        }
        else
        {
            {
                std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);
                g_pendingLocationChecks.push_back({
                    eventId,
                    locationName,
                    jsonLine,
                    std::chrono::steady_clock::now()
                    });
            }

            // Persiste le marqueur de déduplication et le check en attente
            // dans la même sauvegarde de session.
            saved = SavePluginStateLocked();
        }
    }

    if (alreadyDiscovered)
    {
        char buffer[256];
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[CITY] Duplicate visit ignored | City=%s",
            canonicalCity
        );
        LogMessage(SPF_LOG_INFO, buffer);
        return;
    }

    char buffer[384];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP CITY] Discovery check queued | City=%s | Location=%s | EventID=%s",
        canonicalCity,
        locationName.c_str(),
        eventId.c_str()
    );
    LogMessage(SPF_LOG_INFO, buffer);

    if (!saved)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP CITY] Could not persist city discovery check"
        );
    }
}

// ============================================================
// DELIVERY CITY GOAL - FIRST COMPLETED DELIVERY PER CITY
// ============================================================

static void QueueDeliveryCityLocationCheck(const std::string& cityName)
{
    const char* canonicalCity = GetCanonicalBaseGameCity(cityName);
    if (!canonicalCity)
    {
        char buffer[320]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[DELIVERY CITY] Ignored unsupported/non-base-game city: %s",
            cityName.c_str()
        );
        LogMessage(SPF_LOG_WARN, buffer);
        return;
    }

    const int cityIndex = FindBaseGameCityIndex(canonicalCity);
    if (cityIndex < 0)
        return;

    // Every supported city keeps its own visible reward Location, even when
    // it is not one of the randomly selected final-goal target cities.
    const std::string locationName = std::string("Delivery City: ") + canonicalCity;
    const std::string eventId = "ets2-delivery-city-" + std::to_string(cityIndex);
    const std::string jsonLine =
        "{\"type\":\"location_check\","
        "\"event_id\":\"" + eventId + "\","
        "\"location_name\":\"" + locationName + "\"}\n";

    bool alreadyCheckedLocally = false;
    bool isRequiredGoalCity = false;
    bool goalCitiesReady = false;
    bool saved = true;
    size_t completedGoalCityCount = 0;
    size_t requiredGoalCityCount = 0;
    {
        std::lock_guard<std::mutex> progressLock(g_progressMutex);
        const auto inserted = g_deliveryCities.insert(canonicalCity);
        alreadyCheckedLocally = !inserted.second;

        if (inserted.second)
        {
            {
                std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);
                g_pendingLocationChecks.push_back({
                    eventId,
                    locationName,
                    jsonLine,
                    std::chrono::steady_clock::now()
                    });
            }
            saved = SavePluginStateLocked();
        }

        goalCitiesReady = g_deliveryCityGoalCitiesReceived.load(std::memory_order_acquire);
        requiredGoalCityCount = g_requiredDeliveryCities.size();
        isRequiredGoalCity = g_requiredDeliveryCities.find(canonicalCity) != g_requiredDeliveryCities.end();
        completedGoalCityCount = CountCompletedRequiredDeliveryCitiesLocked();

        if (goalCitiesReady && requiredGoalCityCount > 0 &&
            completedGoalCityCount >= requiredGoalCityCount)
        {
            g_deliveryCityGoalCompletionPending.store(true, std::memory_order_release);
        }
    }

    if (alreadyCheckedLocally)
    {
        char buffer[256]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[DELIVERY CITY] Duplicate delivery city ignored | City=%s",
            canonicalCity
        );
        LogMessage(SPF_LOG_INFO, buffer);
        return;
    }

    char buffer[512]{};
    if (goalCitiesReady)
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP DELIVERY CITY] First completed delivery in city | City=%s | FinalGoalTarget=%s | GoalProgress=%llu/%llu | RewardLocation=%s",
            canonicalCity,
            isRequiredGoalCity ? "YES" : "NO",
            static_cast<unsigned long long>(completedGoalCityCount),
            static_cast<unsigned long long>(requiredGoalCityCount),
            locationName.c_str()
        );
    }
    else
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP DELIVERY CITY] First completed delivery in city | City=%s | Goal target list not received yet | RewardLocation=%s",
            canonicalCity,
            locationName.c_str()
        );
    }
    LogMessage(SPF_LOG_INFO, buffer);

    if (!saved)
        LogMessage(SPF_LOG_ERROR, "[AP DELIVERY CITY] Could not persist delivery-city check");

    if (goalCitiesReady && requiredGoalCityCount > 0 &&
        completedGoalCityCount >= requiredGoalCityCount)
    {
        g_deliveryCityGoalCompletionPending.store(true, std::memory_order_release);
        LogMessage(SPF_LOG_INFO,
            "[AP GOAL] All required delivery cities completed; goal completion queued for the Archipelago client");
    }
}

static int FindTelemetryCityIndex(const char* cityId, const char* cityName)
{
    if (cityId && cityId[0] != '\0')
    {
        const std::string id(cityId);
        int index = FindBaseGameCityIndex(id);
        if (index >= 0)
            return index;

        // Some SCS identifiers are qualified (for example "city.luxembourg").
        const size_t separator = id.find_last_of("./\\");
        if (separator != std::string::npos && separator + 1 < id.size())
        {
            index = FindBaseGameCityIndex(id.substr(separator + 1));
            if (index >= 0)
                return index;
        }
    }

    if (cityName && cityName[0] != '\0')
        return FindBaseGameCityIndex(cityName);

    return -1;
}

static void QueueDeliveryCityLocationChecks(const SPF_JobConstants& jobConstants)
{
    if (!g_apSlotReady.load(std::memory_order_acquire) ||
        !g_deliveryCitiesGoalReceived.load(std::memory_order_acquire) ||
        !g_deliveryCityCountingReceived.load(std::memory_order_acquire))
    {
        LogMessage(SPF_LOG_WARN,
            "[DELIVERY CITY] Skipped: Archipelago slot goal settings are not ready yet");
        return;
    }

    const uint64_t mode = g_deliveryCityCountingMode.load(std::memory_order_relaxed);
    auto queueField = [](const char* id, const char* name, const char* fieldLabel)
        {
            const int index = FindTelemetryCityIndex(id, name);
            if (index < 0 || static_cast<size_t>(index) >= BASE_GAME_CITY_COUNT)
            {
                char buffer[384]{};
                std::snprintf(
                    buffer,
                    sizeof(buffer),
                    "[DELIVERY CITY] Could not map %s city | id='%s' | name='%s'",
                    fieldLabel,
                    id ? id : "",
                    name ? name : ""
                );
                LogMessage(SPF_LOG_WARN, buffer);
                return;
            }
            QueueDeliveryCityLocationCheck(BASE_GAME_CITIES[static_cast<size_t>(index)]);
        };

    // Choice values are defined in options.py:
    // 0 = destination, 1 = both, 2 = source.
    if (mode == 0 || mode == 1)
    {
        queueField(
            jobConstants.destination_city_id,
            jobConstants.destination_city,
            "destination"
        );
    }

    if (mode == 1 || mode == 2)
    {
        queueField(
            jobConstants.source_city_id,
            jobConstants.source_city,
            "source"
        );
    }
}

// ------------------------------------------------------------
// WAIT
// ------------------------------------------------------------

static void WaitForBridgeRetry()
{
    std::unique_lock<std::mutex> lock(g_bridgeWaitMutex);

    g_bridgeWaitCv.wait_for(
        lock,
        std::chrono::seconds(2),
        []()
        {
            return g_bridgeStop.load();
        }
    );
}

// ------------------------------------------------------------
// TCP SEND
// ------------------------------------------------------------

static bool BridgeSendAll(
    SOCKET socketHandle,
    const char* data,
    int length
)
{
    int sent = 0;

    while (sent < length && !g_bridgeStop.load())
    {
        const int result = send(
            socketHandle,
            data + sent,
            length - sent,
            0
        );

        if (result == SOCKET_ERROR || result == 0)
            return false;

        sent += result;
    }

    return sent == length;
}

static std::string EscapeJsonString(const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size() + 16);

    for (unsigned char ch : value)
    {
        switch (ch)
        {
        case '\"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (ch < 0x20)
            {
                char unicodeEscape[7]{};
                std::snprintf(
                    unicodeEscape,
                    sizeof(unicodeEscape),
                    "\\u%04x",
                    static_cast<unsigned int>(ch)
                );
                escaped += unicodeEscape;
            }
            else
            {
                escaped.push_back(static_cast<char>(ch));
            }
            break;
        }
    }

    return escaped;
}

// Called only by ArchipelagoBridgeWorker, which owns the connected socket.
// A failed send puts the current log back at the front for the next connection.
static bool SendPendingBridgeLogs(SOCKET socketHandle)
{
    constexpr size_t MAX_LOGS_PER_PUMP = 64;

    for (size_t sentCount = 0; sentCount < MAX_LOGS_PER_PUMP; ++sentCount)
    {
        PendingBridgeLog pending;
        bool haveMessage = false;

        {
            std::lock_guard<std::mutex> lock(g_bridgeLogMutex);
            if (!g_pendingBridgeLogs.empty())
            {
                pending = std::move(g_pendingBridgeLogs.front());
                g_pendingBridgeLogs.pop_front();
                haveMessage = true;
            }
            else if (g_droppedBridgeLogCount > 0)
            {
                pending.level = "warning";
                pending.message =
                    "[SPF LOG] Some messages were omitted because the forwarding queue was full (count=" +
                    std::to_string(g_droppedBridgeLogCount) + ")";
                g_droppedBridgeLogCount = 0;
                haveMessage = true;
            }
        }

        if (!haveMessage)
            return true;

        const std::string jsonLine =
            std::string("{\"type\":\"log\",\"level\":\"") +
            pending.level +
            "\",\"message\":\"" +
            EscapeJsonString(pending.message) +
            "\"}\n";

        if (!BridgeSendAll(
            socketHandle,
            jsonLine.c_str(),
            static_cast<int>(jsonLine.size())
        ))
        {
            std::lock_guard<std::mutex> lock(g_bridgeLogMutex);
            g_pendingBridgeLogs.push_front(std::move(pending));
            while (g_pendingBridgeLogs.size() > MAX_PENDING_BRIDGE_LOGS)
            {
                g_pendingBridgeLogs.pop_back();
                ++g_droppedBridgeLogCount;
            }
            return false;
        }
    }

    return true;
}

// ============================================================
// SEND PENDING LOCATION CHECKS
// ============================================================

static bool SendPendingLocationChecks(SOCKET socketHandle)
{
    std::vector<std::string> messages;

    const auto now = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        for (auto& check : g_pendingLocationChecks)
        {
            if (now >= check.nextAttempt)
            {
                // Éviter les renvois trop fréquents si Python
                // n'a pas encore répondu.
                check.nextAttempt =
                    now + std::chrono::seconds(5);

                messages.push_back(check.jsonLine);
            }
        }
    }

    for (const auto& message : messages)
    {
        if (!BridgeSendAll(
            socketHandle,
            message.c_str(),
            static_cast<int>(message.size())
        ))
        {
            LogMessage(
                SPF_LOG_WARN,
                "[AP CHECK] Failed to send location check"
            );

            return false;
        }

        LogMessage(
            SPF_LOG_INFO,
            "[AP CHECK] Location check sent to Python"
        );
    }

    // Keep retrying until Python acknowledges the goal. The event is idempotent:
    // mark_goal_complete() persists the result and safely accepts repeated requests.
    if (g_deliveryCityGoalCompletionPending.load(std::memory_order_acquire))
    {
        static auto nextGoalAttempt =
            (std::chrono::steady_clock::time_point::min)();
        const auto goalNow = std::chrono::steady_clock::now();
        if (goalNow >= nextGoalAttempt)
        {
            const std::string goalMessage =
                std::string("{\"type\":\"goal_complete\",\"event_id\":\"") +
                DELIVERY_CITY_GOAL_EVENT_ID + "\"}\n";

            if (!BridgeSendAll(
                socketHandle,
                goalMessage.c_str(),
                static_cast<int>(goalMessage.size())
            ))
            {
                LogMessage(SPF_LOG_WARN,
                    "[AP GOAL] Failed to send goal completion; reconnect/retry will follow");
                return false;
            }

            nextGoalAttempt = goalNow + std::chrono::seconds(5);
            LogMessage(SPF_LOG_INFO,
                "[AP GOAL] Goal completion sent to Python; waiting for acknowledgement");
        }
    }

    return true;
}

// ------------------------------------------------------------
// JSON TYPE EXTRACTION
// ------------------------------------------------------------

// Le handshake utilise uniquement le champ "type".
// Il n'est pas nécessaire d'introduire une bibliothèque JSON
// externe pour cette première étape.

static std::string GetJsonStringField(
    const std::string& json,
    const char* field
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return {};

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return {};

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    // A JSON null or another non-string value is not a string field.
    if (position >= json.length() || json[position] != '"')
        return {};

    ++position;

    std::string value;

    while (position < json.length())
    {
        const char ch = json[position++];

        if (ch == '"')
            return value;

        if (ch == '\\' && position < json.length())
        {
            const char escaped = json[position++];

            switch (escaped)
            {
            case '"':  value.push_back('"');  break;
            case '\\': value.push_back('\\'); break;
            case '/':  value.push_back('/');  break;
            case 'b':  value.push_back('\b'); break;
            case 'f':  value.push_back('\f'); break;
            case 'n':  value.push_back('\n'); break;
            case 'r':  value.push_back('\r'); break;
            case 't':  value.push_back('\t'); break;
            default:
                // Unicode escape sequences are not needed for our protocol
                // identifiers; preserve the escaped character rather than
                // reading beyond the string.
                value.push_back(escaped);
                break;
            }

            continue;
        }

        value.push_back(ch);
    }

    return {};
}

static bool GetJsonStringArrayField(
    const std::string& json,
    const char* field,
    std::vector<std::string>& values
)
{
    const std::string key = std::string("\"") + field + "\"";
    const size_t keyPosition = json.find(key);
    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition = json.find(':', keyPosition + key.length());
    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;
    while (position < json.size() &&
        std::isspace(static_cast<unsigned char>(json[position])))
        ++position;

    if (position >= json.size() || json[position] != '[')
        return false;
    ++position;

    std::vector<std::string> parsed;
    while (position < json.size())
    {
        while (position < json.size() &&
            std::isspace(static_cast<unsigned char>(json[position])))
            ++position;

        if (position >= json.size())
            return false;
        if (json[position] == ']')
        {
            values = std::move(parsed);
            return true;
        }
        if (json[position] != '"')
            return false;
        ++position;

        std::string value;
        bool closed = false;
        while (position < json.size())
        {
            const char ch = json[position++];
            if (ch == '"')
            {
                closed = true;
                break;
            }
            if (ch == '\\')
            {
                if (position >= json.size())
                    return false;
                const char escaped = json[position++];
                switch (escaped)
                {
                case '"': value.push_back('"'); break;
                case '\\': value.push_back('\\'); break;
                case '/': value.push_back('/'); break;
                case 'b': value.push_back('\b'); break;
                case 'f': value.push_back('\f'); break;
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                default: return false; // City names do not need \u escapes (UTF-8 is sent directly).
                }
            }
            else
            {
                value.push_back(ch);
            }
        }
        if (!closed)
            return false;
        parsed.push_back(std::move(value));

        while (position < json.size() &&
            std::isspace(static_cast<unsigned char>(json[position])))
            ++position;
        if (position >= json.size())
            return false;
        if (json[position] == ',')
        {
            ++position;
            continue;
        }
        if (json[position] == ']')
        {
            values = std::move(parsed);
            return true;
        }
        return false;
    }

    return false;
}

static size_t CountCompletedRequiredDeliveryCitiesLocked()
{
    size_t completed = 0;
    for (const auto& requiredCity : g_requiredDeliveryCities)
    {
        if (g_deliveryCities.find(requiredCity) != g_deliveryCities.end())
            ++completed;
    }
    return completed;
}

static bool GetJsonUInt64Field(
    const std::string& json,
    const char* field,
    uint64_t& value
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    if (position >= json.length() ||
        !std::isdigit(static_cast<unsigned char>(json[position])))
    {
        return false;
    }

    const char* begin = json.c_str() + position;
    char* end = nullptr;

    errno = 0;
    const unsigned long long parsed = std::strtoull(begin, &end, 10);

    if (errno == ERANGE || end == begin)
        return false;

    value = static_cast<uint64_t>(parsed);
    return true;
}

static void ApplyCityDiscoveryRadiusFromMessage(const std::string& message)
{
    uint64_t rawRadius = 0;
    if (!GetJsonUInt64Field(message, "city_discovery_radius", rawRadius))
        return;

    const double radius = static_cast<double>(rawRadius);
    if (radius < MIN_CITY_DISCOVERY_RADIUS_METERS ||
        radius > MAX_CITY_DISCOVERY_RADIUS_METERS)
    {
        LogMessage(SPF_LOG_WARN,
            "[CITY CONFIG] Ignored city_discovery_radius outside allowed range (100-5000 m)");
        return;
    }

    const double previous = g_cityDiscoveryRadiusMeters.exchange(radius);
    const bool firstConfiguration = !g_cityDiscoveryRadiusReceived.exchange(true);
    if (firstConfiguration || previous != radius)
    {
        char buffer[192]{};
        std::snprintf(buffer, sizeof(buffer),
            "[CITY CONFIG] Discovery radius received from slot: %.0f m%s",
            radius, previous != radius ? " (updated)" : "");
        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void ApplyDeliveryLocationCountFromMessage(
    const std::string& message
)
{
    uint64_t rawCount = 0;

    if (!GetJsonUInt64Field(
        message,
        "delivery_location_count",
        rawCount
    ))
    {
        return;
    }

    if (rawCount > MAX_DELIVERY_LOCATIONS)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[DELIVERY CONFIG] Ignored delivery_location_count outside allowed range (0-1000)"
        );
        return;
    }

    const uint64_t previous =
        g_deliveryLocationCount.exchange(rawCount);

    const bool firstConfiguration =
        !g_deliveryLocationCountReceived.exchange(true);

    if (firstConfiguration || previous != rawCount)
    {
        char buffer[192]{};

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[DELIVERY CONFIG] Delivery Location count received from slot: %llu%s",
            static_cast<unsigned long long>(rawCount),
            previous != rawCount ? " (updated)" : ""
        );

        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void ApplyLevelLocationCountFromMessage(const std::string& message)
{
    uint64_t rawCount = 0;

    if (!GetJsonUInt64Field(message, "level_location_count", rawCount))
        return;

    if (rawCount > MAX_LEVEL_LOCATIONS)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[LEVEL CONFIG] Ignored level_location_count outside allowed range (0-150)"
        );
        return;
    }

    const uint64_t previous = g_levelLocationCount.exchange(rawCount);
    const bool firstConfiguration = !g_levelLocationCountReceived.exchange(true);

    if (firstConfiguration || previous != rawCount)
    {
        char buffer[192]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[LEVEL CONFIG] Level Location count received from slot: %llu%s",
            static_cast<unsigned long long>(rawCount),
            previous != rawCount ? " (updated)" : ""
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void ApplyDeliveryCitiesGoalFromMessage(const std::string& message)
{
    uint64_t rawGoal = 0;
    if (!GetJsonUInt64Field(message, "delivery_cities_goal", rawGoal))
        return;

    if (rawGoal < 1 || rawGoal > BASE_GAME_CITY_COUNT ||
        rawGoal > MAX_DELIVERY_CITIES_GOAL)
    {
        LogMessage(SPF_LOG_ERROR,
            "[AP GOAL CONFIG] Rejected delivery_cities_goal: this build supports 1..BASE_GAME_CITY_COUNT base-game cities");
        return;
    }

    const uint64_t previous = g_deliveryCitiesGoal.exchange(rawGoal);
    const bool firstConfiguration = !g_deliveryCitiesGoalReceived.exchange(true);

    bool goalAlreadyComplete = false;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        const size_t requiredCount = g_requiredDeliveryCities.size();
        const size_t completedCount = CountCompletedRequiredDeliveryCitiesLocked();
        goalAlreadyComplete =
            g_deliveryCityGoalCitiesReceived.load(std::memory_order_acquire) &&
            requiredCount == rawGoal && requiredCount > 0 &&
            completedCount >= requiredCount;
    }
    g_deliveryCityGoalCompletionPending.store(goalAlreadyComplete, std::memory_order_release);

    if (firstConfiguration || previous != rawGoal)
    {
        char buffer[192]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP GOAL CONFIG] Required number of specific delivery cities: %llu%s",
            static_cast<unsigned long long>(rawGoal),
            previous != rawGoal ? " (updated)" : ""
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void ApplyDeliveryCitiesGoalCitiesFromMessage(const std::string& message)
{
    std::vector<std::string> rawCities;
    if (!GetJsonStringArrayField(message, "delivery_cities_goal_cities", rawCities))
        return;

    // Invalidate the previous slot's target list before validating this update.
    // If the new list is malformed, the plugin must not keep counting against
    // stale target cities from the previous connection/session.
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_requiredDeliveryCities.clear();
        g_deliveryCityGoalCitiesReceived.store(false, std::memory_order_release);
    }
    g_deliveryCityGoalCompletionPending.store(false, std::memory_order_release);

    if (rawCities.empty() && GetJsonStringField(message, "session_id").empty())
        return; // The bridge may handshake before the Archipelago slot connects.

    std::set<std::string> requiredCities;
    for (const auto& rawCity : rawCities)
    {
        const char* canonical = GetCanonicalBaseGameCity(rawCity);
        if (!canonical)
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP GOAL CONFIG] Rejected target city list: a city is not supported by this ETS2 World");
            return;
        }
        requiredCities.insert(canonical);
    }

    const uint64_t configuredGoal = g_deliveryCitiesGoal.load(std::memory_order_relaxed);
    if (requiredCities.empty() || requiredCities.size() != configuredGoal)
    {
        char buffer[256]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP GOAL CONFIG] Rejected target city list: received=%llu | expected=%llu",
            static_cast<unsigned long long>(requiredCities.size()),
            static_cast<unsigned long long>(configuredGoal)
        );
        LogMessage(SPF_LOG_ERROR, buffer);
        return;
    }

    size_t completedCount = 0;
    size_t targetCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_requiredDeliveryCities = std::move(requiredCities);
        g_deliveryCityGoalCitiesReceived.store(true, std::memory_order_release);
        targetCount = g_requiredDeliveryCities.size();
        completedCount = CountCompletedRequiredDeliveryCitiesLocked();
    }

    const bool complete = targetCount > 0 && completedCount >= targetCount;
    g_deliveryCityGoalCompletionPending.store(complete, std::memory_order_release);

    std::ostringstream cityList;
    bool first = true;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        for (const auto& city : g_requiredDeliveryCities)
        {
            if (!first)
                cityList << ", ";
            cityList << city;
            first = false;
        }
    }

    std::string logLine = "[AP GOAL CONFIG] Required target cities (" +
        std::to_string(targetCount) + "): " + cityList.str();
    LogMessage(SPF_LOG_INFO, logLine.c_str());

    if (complete)
    {
        LogMessage(SPF_LOG_INFO,
            "[AP GOAL] Persisted progress already satisfies every selected target city");
    }
}

static void ApplyDeliveryCityCountingFromMessage(const std::string& message)
{
    uint64_t rawMode = 0;
    if (!GetJsonUInt64Field(message, "delivery_city_counting", rawMode))
        return;

    if (rawMode > 2)
    {
        LogMessage(SPF_LOG_ERROR,
            "[AP GOAL CONFIG] Rejected delivery_city_counting value (expected 0, 1, or 2)");
        return;
    }

    const uint64_t previous = g_deliveryCityCountingMode.exchange(rawMode);
    const bool firstConfiguration =
        !g_deliveryCityCountingReceived.exchange(true);
    if (firstConfiguration || previous != rawMode)
    {
        const char* modeName = rawMode == 0 ? "destination only" :
            (rawMode == 1 ? "source + destination" : "source only");
        char buffer[192]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP GOAL CONFIG] Delivery-city counting mode: %s",
            modeName
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void ApplyPlayerNameFromMessage(const std::string& message)
{
    const std::string playerName = GetJsonStringField(message, "player_name");
    if (playerName.empty())
        return;

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(g_apPlayerNameMutex);
        if (g_apPlayerName != playerName)
        {
            g_apPlayerName = playerName;
            changed = true;
        }
    }

    if (changed)
    {
        char buffer[256]{};
        std::snprintf(buffer, sizeof(buffer),
            "[AP UI] Player name received: %s", playerName.c_str());
        LogMessage(SPF_LOG_INFO, buffer);
    }
}

static void EnqueueUiNotification(
    const std::string& notification,
    UiNotificationType type = SPF_NOTIFICATION_SUCCESS
)
{
    if (notification.empty())
        return;

    size_t pendingCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_uiNotificationMutex);

        // Keep the queue bounded. When full, discard the oldest pending
        // notification so newer Archipelago item notifications can pass.
        if (g_pendingUiNotifications.size() >= MAX_PENDING_UI_NOTIFICATIONS)
            g_pendingUiNotifications.pop_front();

        g_pendingUiNotifications.push_back({ notification, type });
        pendingCount = g_pendingUiNotifications.size();
    }

    char buffer[160]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP UI] Notification queued | Pending=%llu",
        static_cast<unsigned long long>(pendingCount)
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// Queue the skill warning only after both conditions are met:
// - SPF has reported that the game world is ready;
// - ETS2 has reported a level transition to level 1 or higher.
// Calls from initialization/internal game paths are collapsed by a short cooldown.
static void QueueSkillBlockWarningIfEligible(
    const char* source,
    uintptr_t callerAddress
)
{
    if (!g_gameWorldReady.load(std::memory_order_acquire))
        return;

    if (!g_skillBlockWarningArmed.load(std::memory_order_acquire))
        return;

    const int64_t nowMs = static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
        );

    int64_t previousMs = g_lastSkillBlockWarningAtMs.load(
        std::memory_order_relaxed
    );

    for (;;)
    {
        if (previousMs != 0 &&
            nowMs - previousMs < SKILL_BLOCK_WARNING_COOLDOWN_MS)
        {
            return;
        }

        if (g_lastSkillBlockWarningAtMs.compare_exchange_weak(
            previousMs,
            nowMs,
            std::memory_order_acq_rel,
            std::memory_order_relaxed
        ))
        {
            break;
        }
    }

    EnqueueUiNotification(
        "SKILL BLOCKED BY ARCHIPELAGO\n"
        "Skill upgrades are Archipelago items.\n"
        "Press ESC to leave this screen.",
        SPF_NOTIFICATION_WARNING
    );

    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(
        GetModuleHandleW(nullptr)
        );
    const uintptr_t callerRva =
        callerAddress >= gameBase ? callerAddress - gameBase : 0;

    char buffer[320]{};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL BLOCK] Warning queued | Source=%s | CallerRVA=0x%llX | Cooldown=%lldms",
        source ? source : "unknown",
        static_cast<unsigned long long>(callerRva),
        static_cast<long long>(SKILL_BLOCK_WARNING_COOLDOWN_MS)
    );
    LogMessage(SPF_LOG_INFO, buffer);
}

static void QueueReceivedItemNotification(
    const std::string& itemName,
    const std::string& sourcePlayerName,
    const std::string& sourceLocationName
)
{
    if (itemName.empty())
        return;

    std::string notification =
        "ITEM RECEIVED\n" + itemName;

    if (!sourcePlayerName.empty())
    {
        notification += "\nFrom: " + sourcePlayerName;
    }
    else if (sourceLocationName == "Starting inventory")
    {
        notification += "\nFrom: Starting inventory";
    }
    else
    {
        notification += "\nFrom: Unknown sender";
    }

    EnqueueUiNotification(notification);
}

static bool GetJsonBoolField(
    const std::string& json,
    const char* field,
    bool& value
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    if (json.compare(position, 4, "true") == 0)
    {
        value = true;
        return true;
    }

    if (json.compare(position, 5, "false") == 0)
    {
        value = false;
        return true;
    }

    return false;
}


// ============================================================
// LOCATION ACK HANDLING
// ============================================================

static void HandleLocationAck(const std::string& message)
{
    const std::string eventId =
        GetJsonStringField(message, "event_id");

    bool accepted = false;

    if (eventId.empty() ||
        !GetJsonBoolField(message, "accepted", accepted))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Invalid location acknowledgement"
        );
        return;
    }

    bool found = false;

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        auto it = std::find_if(
            g_pendingLocationChecks.begin(),
            g_pendingLocationChecks.end(),
            [&eventId](const PendingLocationCheck& check)
            {
                return check.eventId == eventId;
            }
        );

        if (it == g_pendingLocationChecks.end())
            return;

        found = true;

        if (accepted)
        {
            g_pendingLocationChecks.erase(it);
        }
        else
        {
            it->nextAttempt =
                std::chrono::steady_clock::now() +
                std::chrono::seconds(3);
        }
    }

    if (found && !SavePluginState())
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP CHECK] Failed to persist location acknowledgement state"
        );
    }

    if (found && accepted)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[AP CHECK] Location accepted by Python; no toast shown (item receipts have their own notification)"
        );
    }
    else if (found)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Location rejected by Python; retry scheduled"
        );
    }
}

// ============================================================
// ARCHIPELAGO RECEIVED ITEMS
// ============================================================

// Apply one ReceivedItems entry from the Python client.
//
// The durable identity is (session_id, index), not a Location ID.
// The Python client only advances its own cursor after receiving item_ack.
static bool HandleReceivedItem(
    const std::string& message,
    SOCKET socketHandle
)
{
    const std::string sessionId =
        GetJsonStringField(message, "session_id");

    const std::string itemKind =
        GetJsonStringField(message, "item_kind");
    const std::string itemName =
        GetJsonStringField(message, "item_name");
    const std::string sourcePlayerName =
        GetJsonStringField(message, "source_player_name");
    const std::string sourceLocationName =
        GetJsonStringField(message, "source_location_name");

    uint64_t sourceLocationId = 0;
    GetJsonUInt64Field(message, "source_location", sourceLocationId);

    uint64_t protocolVersion = 0;
    uint64_t itemIndex = 0;
    uint64_t expectedIndex = 0;

    if (!GetJsonUInt64Field(message, "protocol", protocolVersion) ||
        protocolVersion != AP_BRIDGE_PROTOCOL ||
        !IsSafeSessionId(sessionId) ||
        !GetJsonUInt64Field(message, "index", itemIndex))
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP ITEM] Invalid received_item message (missing session_id or index)"
        );
        return true; // Keep the TCP connection alive; no ACK is sent.
    }

    char receivedBuffer[768]{};
    std::snprintf(
        receivedBuffer,
        sizeof(receivedBuffer),
        "[AP ITEM] Received from Python | session=%s | index=%llu | item_name=%s | item_kind=%s | source_player=%s | source_location=%s",
        sessionId.c_str(),
        static_cast<unsigned long long>(itemIndex),
        itemName.empty() ? "<empty>" : itemName.c_str(),
        itemKind.empty() ? "<empty>" : itemKind.c_str(),
        sourcePlayerName.empty() ? "<unknown>" : sourcePlayerName.c_str(),
        sourceLocationName.empty() ? "<unknown>" : sourceLocationName.c_str()
    );
    LogMessage(SPF_LOG_INFO, receivedBuffer);

    if (!LoadPluginStateForSession(sessionId))
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP ITEM] Unable to load persistent state for received item"
        );
        return true;
    }

    bool duplicate = false;
    bool outOfOrder = false;
    bool unsupported = false;
    bool suppressNotification = false;

    int64_t newLimit = 0;
    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;
    size_t pendingTruckCount = 0;
    int receivedSkillIndex = -1;
    uint32_t receivedSkillCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        if (g_activeSessionId != sessionId)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP ITEM] Session changed while processing received item"
            );
            return true;
        }

        expectedIndex = g_nextItemIndex;

        if (itemIndex < g_nextItemIndex)
        {
            // Previous application was persisted but its ACK may have been lost.
            duplicate = true;
        }
        else if (itemIndex > g_nextItemIndex)
        {
            // Do not ACK a gap: Python will retry and/or request a resync.
            outOfOrder = true;
        }
        else
        {
            const int64_t previousPermanent = g_permanentQuickJobs;
            const int64_t previousTemporary = g_temporaryQuickJobsAvailable;
            const uint64_t previousIndex = g_nextItemIndex;
            const size_t previousTruckQueueSize = g_pendingTruckRewards.size();
            uint32_t previousSkillUpgradeCounts[6]{};
            for (size_t i = 0; i < 6; ++i)
                previousSkillUpgradeCounts[i] = g_skillUpgradeCounts[i];

            if (itemKind == "temporary_quick_job")
            {
                if (g_temporaryQuickJobsAvailable < MAX_QUICK_JOBS)
                    ++g_temporaryQuickJobsAvailable;
                else
                    unsupported = true; // Valid item, but capacity is already capped.
            }
            else if (itemKind == "permanent_quick_job")
            {
                if (g_permanentQuickJobs < MAX_QUICK_JOBS)
                    ++g_permanentQuickJobs;
                else
                    unsupported = true;
            }
            else if (const char* truckId = GetTruckIdForItemKind(itemKind))
            {
                // L'item est acquis dès que la récompense est durablement
                // placée dans la file. La commande jeu sera exécutée plus tard,
                // lorsque le monde est chargé et qu'aucune mission n'est active.
                g_pendingTruckRewards.emplace_back(truckId);
            }
            else if (itemKind == "delivery_city_completed" ||
                itemName == "Delivery City Completed")
            {
                // Internal progression token locked to every Delivery City Location.
                // Rebuild local progress from the source Location ID on a new PC/profile.
                constexpr uint64_t LOCATION_ID_BASE = 0x455453330000ULL;
                constexpr uint64_t DELIVERY_CITY_REWARD_LOCATION_ID_OFFSET = 0x2000ULL;
                constexpr uint64_t DELIVERY_CITY_GOAL_LOCATION_ID_OFFSET = 0x3000ULL;
                const uint64_t firstDeliveryCityRewardLocation =
                    LOCATION_ID_BASE + DELIVERY_CITY_REWARD_LOCATION_ID_OFFSET;
                const uint64_t firstDeliveryCityGoalLocation =
                    LOCATION_ID_BASE + DELIVERY_CITY_GOAL_LOCATION_ID_OFFSET;

                const char* canonical = nullptr;
                if (sourceLocationId >= firstDeliveryCityGoalLocation &&
                    sourceLocationId < firstDeliveryCityGoalLocation + BASE_GAME_CITY_COUNT)
                {
                    const size_t cityIndex = static_cast<size_t>(
                        sourceLocationId - firstDeliveryCityGoalLocation);
                    canonical = BASE_GAME_CITIES[cityIndex];
                }
                else if (sourceLocationId >= firstDeliveryCityRewardLocation &&
                    sourceLocationId < firstDeliveryCityRewardLocation + BASE_GAME_CITY_COUNT)
                {
                    // Backward compatibility with older seeds where the token
                    // was directly placed on the visible Delivery City Location.
                    const size_t cityIndex = static_cast<size_t>(
                        sourceLocationId - firstDeliveryCityRewardLocation);
                    canonical = BASE_GAME_CITIES[cityIndex];
                }
                else
                {
                    constexpr const char* DELIVERY_CITY_GOAL_PREFIX = "Delivery City Goal: ";
                    constexpr const char* DELIVERY_CITY_PREFIX = "Delivery City: ";
                    if (sourceLocationName.compare(0, std::strlen(DELIVERY_CITY_GOAL_PREFIX), DELIVERY_CITY_GOAL_PREFIX) == 0)
                    {
                        const std::string cityName = sourceLocationName.substr(std::strlen(DELIVERY_CITY_GOAL_PREFIX));
                        canonical = GetCanonicalBaseGameCity(cityName);
                    }
                    else if (sourceLocationName.compare(0, std::strlen(DELIVERY_CITY_PREFIX), DELIVERY_CITY_PREFIX) == 0)
                    {
                        const std::string cityName = sourceLocationName.substr(std::strlen(DELIVERY_CITY_PREFIX));
                        canonical = GetCanonicalBaseGameCity(cityName);
                    }
                }

                if (canonical)
                    g_deliveryCities.insert(canonical);

                const size_t requiredCount = g_requiredDeliveryCities.size();
                const size_t completedRequiredCount = CountCompletedRequiredDeliveryCitiesLocked();
                const bool requiredCitiesReady =
                    g_deliveryCityGoalCitiesReceived.load(std::memory_order_acquire);
                if (requiredCitiesReady && requiredCount > 0 &&
                    completedRequiredCount >= requiredCount)
                {
                    g_deliveryCityGoalCompletionPending.store(true, std::memory_order_release);
                }

                unsupported = true;
                suppressNotification = true;
            }
            else if ((receivedSkillIndex = GetSkillIndexForItemKind(itemKind)) >= 0)
            {
                // The durable per-skill counter is the desired final rank/count.
                // Applying it from OnUpdate is idempotent, including after a crash
                // between modifying ETS2 memory and saving plugin state.
                if (g_skillUpgradeCounts[receivedSkillIndex] < MAX_SKILL_UPGRADES_PER_CATEGORY)
                    ++g_skillUpgradeCounts[receivedSkillIndex];
                else
                    unsupported = true; // Category already reached its six upgrades.

                receivedSkillCount = g_skillUpgradeCounts[receivedSkillIndex];
            }
            else
            {
                // Unknown item kinds are deliberately ignored but acknowledged,
                // as required by the bridge protocol, so they do not block later items.
                unsupported = true;
            }

            ++g_nextItemIndex;

            // Persist the effect and the ReceivedItems cursor BEFORE sending ACK.
            if (!SavePluginStateLocked())
            {
                g_permanentQuickJobs = previousPermanent;
                g_temporaryQuickJobsAvailable = previousTemporary;
                g_nextItemIndex = previousIndex;
                g_pendingTruckRewards.resize(previousTruckQueueSize);
                for (size_t i = 0; i < 6; ++i)
                    g_skillUpgradeCounts[i] = previousSkillUpgradeCounts[i];

                LogMessage(
                    SPF_LOG_ERROR,
                    "[AP ITEM] Could not persist item; ACK withheld"
                );
                return true;
            }
        }

        newLimit = (std::clamp<int64_t>)(
            g_permanentQuickJobs + g_temporaryQuickJobsAvailable,
            0,
            MAX_QUICK_JOBS
            );

        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
        pendingTruckCount = g_pendingTruckRewards.size();
    }

    if (!duplicate && receivedSkillIndex >= 0 && !unsupported)
        g_skillRefreshRequested.store(true, std::memory_order_release);

    if (outOfOrder)
    {
        char buffer[256];

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP ITEM] Received index out of order | received=%llu | expected=%llu",
            static_cast<unsigned long long>(itemIndex),
            static_cast<unsigned long long>(expectedIndex)
        );

        LogMessage(SPF_LOG_ERROR, buffer);
        return true; // No ACK: Python must retry/resynchronize.
    }

    if (!duplicate)
        SetQuickJobsDisplayLimit(newLimit);

    // Afficher la notification après sauvegarde de l'item,
    // sans attendre la réussite de l'envoi de item_ack.
    if (!duplicate && !suppressNotification)
    {
        const std::string displayItemName =
            !itemName.empty() ? itemName :
            (!itemKind.empty() ? itemKind : "Archipelago item");

        QueueReceivedItemNotification(
            displayItemName,
            sourcePlayerName,
            sourceLocationName
        );
    }

    // ACK a duplicate only because the previous application was persisted.
    // Unknown/capped items are acknowledged as deliberately ignored.
    char ackMessage[512];

    std::snprintf(
        ackMessage,
        sizeof(ackMessage),
        "{\"type\":\"item_ack\",\"session_id\":\"%s\",\"index\":%llu,\"applied\":true}\n",
        sessionId.c_str(),
        static_cast<unsigned long long>(itemIndex)
    );

    if (!BridgeSendAll(
        socketHandle,
        ackMessage,
        static_cast<int>(std::strlen(ackMessage))
    ))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP ITEM] Failed to send item_ack; Python will retry"
        );
        return false;
    }

    char logBuffer[768];

    std::snprintf(
        logBuffer,
        sizeof(logBuffer),
        "[AP ITEM] %s | Session=%s | Index=%llu | Name=%s | Kind=%s | Source=%s / %s | Permanent=%lld | TemporaryAvailable=%lld | PendingTrucks=%llu | DisplayLimit=%lld",
        duplicate ? "Duplicate already applied; ACK resent" :
        (unsupported ? "Item ignored and acknowledged" : "Item applied/queued and acknowledged"),
        sessionId.c_str(),
        static_cast<unsigned long long>(itemIndex),
        itemName.empty() ? "unknown" : itemName.c_str(),
        itemKind.empty() ? "unknown" : itemKind.c_str(),
        sourcePlayerName.empty() ? "unknown" : sourcePlayerName.c_str(),
        sourceLocationName.empty() ? "unknown" : sourceLocationName.c_str(),
        static_cast<long long>(permanentCount),
        static_cast<long long>(temporaryCount),
        static_cast<unsigned long long>(pendingTruckCount),
        static_cast<long long>(newLimit)
    );

    LogMessage(unsupported ? SPF_LOG_WARN : SPF_LOG_INFO, logBuffer);

    if (!duplicate && receivedSkillIndex >= 0)
    {
        static constexpr const char* SKILL_DISPLAY_NAMES[] = {
            "Long Distance",
            "High Value Cargo",
            "Fragile Cargo",
            "Just-in-Time Delivery",
            "Eco Driving",
            "ADR"
        };

        char skillBuffer[256]{};
        std::snprintf(
            skillBuffer,
            sizeof(skillBuffer),
            "[AP SKILL] Upgrade received | Skill=%s | Unlocks=%u/%u%s",
            SKILL_DISPLAY_NAMES[receivedSkillIndex],
            receivedSkillCount,
            MAX_SKILL_UPGRADES_PER_CATEGORY,
            unsupported ? " | already at maximum" : ""
        );
        LogMessage(unsupported ? SPF_LOG_WARN : SPF_LOG_INFO, skillBuffer);
    }

    //// Show each newly received item only after its effect/cursor was persisted
    //// and item_ack was successfully sent. Retransmitted duplicates stay silent.
    //if (!duplicate)
    //{
    //    const std::string displayItemName =
    //        !itemName.empty() ? itemName :
    //        (!itemKind.empty() ? itemKind : "Archipelago item");
    //    QueueReceivedItemNotification(
    //        displayItemName,
    //        sourcePlayerName,
    //        sourceLocationName
    //    );
    //}

    return true;
}

// ------------------------------------------------------------
// TCP CONNECTION WORKER
// ------------------------------------------------------------

static void ArchipelagoBridgeWorker()
{
    WSADATA wsaData{};

    const int startupResult =
        WSAStartup(MAKEWORD(2, 2), &wsaData);

    if (startupResult != 0)
    {
        QueueBridgeLog(
            SPF_LOG_ERROR,
            "[AP TCP] WSAStartup failed"
        );
        return;
    }

    QueueBridgeLog(
        SPF_LOG_INFO,
        "[AP TCP] Bridge worker started"
    );

    bool waitingMessageSent = false;

    while (!g_bridgeStop.load())
    {
        SOCKET socketHandle = socket(
            AF_INET,
            SOCK_STREAM,
            IPPROTO_TCP
        );

        if (socketHandle == INVALID_SOCKET)
        {
            if (!waitingMessageSent)
            {
                QueueBridgeLog(
                    SPF_LOG_ERROR,
                    "[AP TCP] Unable to create socket"
                );

                waitingMessageSent = true;
            }

            WaitForBridgeRetry();
            continue;
        }

        sockaddr_in serverAddress{};

        serverAddress.sin_family = AF_INET;
        serverAddress.sin_port = htons(AP_BRIDGE_PORT);

        if (InetPtonA(
            AF_INET,
            AP_BRIDGE_HOST,
            &serverAddress.sin_addr
        ) != 1)
        {
            QueueBridgeLog(
                SPF_LOG_ERROR,
                "[AP TCP] Invalid server address"
            );

            closesocket(socketHandle);
            WaitForBridgeRetry();
            continue;
        }

        const int connectionResult = connect(
            socketHandle,
            reinterpret_cast<sockaddr*>(&serverAddress),
            sizeof(serverAddress)
        );

        if (connectionResult == SOCKET_ERROR)
        {
            if (!waitingMessageSent)
            {
                const int error = WSAGetLastError();

                char buffer[256];

                std::snprintf(
                    buffer,
                    sizeof(buffer),
                    "[AP TCP] Python server unavailable | WSA error=%d | retrying",
                    error
                );

                QueueBridgeLog(SPF_LOG_WARN, buffer);

                waitingMessageSent = true;
            }

            closesocket(socketHandle);
            WaitForBridgeRetry();
            continue;
        }

        waitingMessageSent = false;

        // Receive timeout: permet un arrêt propre du thread.
        DWORD timeoutMs = 1000;

        setsockopt(
            socketHandle,
            SOL_SOCKET,
            SO_RCVTIMEO,
            reinterpret_cast<const char*>(&timeoutMs),
            sizeof(timeoutMs)
        );

        QueueBridgeLog(
            SPF_LOG_INFO,
            "[AP TCP] Connected to Python server"
        );

        // ----------------------------------------------------
        // HANDSHAKE
        // ----------------------------------------------------

        char helloMessage[128];

        std::snprintf(
            helloMessage,
            sizeof(helloMessage),
            "{\"type\":\"hello\",\"protocol\":%d}\n",
            AP_BRIDGE_PROTOCOL
        );

        if (!BridgeSendAll(
            socketHandle,
            helloMessage,
            static_cast<int>(std::strlen(helloMessage))
        ))
        {
            QueueBridgeLog(
                SPF_LOG_WARN,
                "[AP TCP] Failed to send hello"
            );

            closesocket(socketHandle);
            WaitForBridgeRetry();
            continue;
        }

        QueueBridgeLog(
            SPF_LOG_INFO,
            "[AP TCP] Hello sent; waiting for welcome"
        );

        // ----------------------------------------------------
        // RECEIVE LOOP
        // ----------------------------------------------------

        std::string receiveBuffer;

        bool handshakeCompleted = false;
        bool protocolRejected = false;
        bool stopConnection = false;

        char temporaryBuffer[4096];

        while (!g_bridgeStop.load())
        {
            const int received = recv(
                socketHandle,
                temporaryBuffer,
                sizeof(temporaryBuffer),
                0
            );

            if (received == SOCKET_ERROR)
            {
                const int error = WSAGetLastError();

                if (error == WSAETIMEDOUT ||
                    error == WSAEWOULDBLOCK)
                {
                    if (handshakeCompleted &&
                        (!SendPendingBridgeLogs(socketHandle) ||
                            !SendPendingLocationChecks(socketHandle)))
                    {
                        break;
                    }

                    continue;
                }

                break;
            }

            if (received == 0)
                break;

            receiveBuffer.append(
                temporaryBuffer,
                received
            );

            // Limite identique au protocole Python.
            if (receiveBuffer.size() > 64 * 1024)
            {
                QueueBridgeLog(
                    SPF_LOG_ERROR,
                    "[AP TCP] Incoming message exceeds 64 KiB"
                );

                break;
            }

            // JSON Lines : un message par ligne.
            size_t newlinePosition = 0;

            while ((newlinePosition = receiveBuffer.find('\n'))
                != std::string::npos)
            {
                std::string line =
                    receiveBuffer.substr(0, newlinePosition);

                receiveBuffer.erase(
                    0,
                    newlinePosition + 1
                );

                if (line.empty())
                    continue;

                const std::string messageType =
                    GetJsonStringField(line, "type");

                if (messageType == "welcome")
                {
                    uint64_t protocolVersion = 0;

                    if (!GetJsonUInt64Field(line, "protocol", protocolVersion) ||
                        protocolVersion != AP_BRIDGE_PROTOCOL)
                    {
                        QueueBridgeLog(
                            SPF_LOG_ERROR,
                            "[AP TCP] Invalid welcome protocol version"
                        );

                        protocolRejected = true;
                        break;
                    }

                    handshakeCompleted = true;
                    g_bridgeConnected.store(true);

                    ApplyCityDiscoveryRadiusFromMessage(line);
                    ApplyDeliveryLocationCountFromMessage(line);
                    ApplyLevelLocationCountFromMessage(line);
                    ApplyDeliveryCitiesGoalFromMessage(line);
                    ApplyDeliveryCitiesGoalCitiesFromMessage(line);
                    ApplyDeliveryCityCountingFromMessage(line);
                    ApplyPlayerNameFromMessage(line);

                    const std::string sessionId =
                        GetJsonStringField(line, "session_id");

                    if (!sessionId.empty())
                    {
                        if (!LoadPluginStateForSession(sessionId))
                        {
                            g_apSlotReady.store(false);
                            QueueBridgeLog(
                                SPF_LOG_ERROR,
                                "[AP STATE] Could not restore Archipelago session state"
                            );
                            QueueBridgeLog(
                                SPF_LOG_ERROR,
                                "[AP SESSION] Slot is connected, but local session state could not be restored"
                            );
                        }
                        else
                        {
                            g_apSlotEverConnected.store(true, std::memory_order_release);
                            g_apServerDisconnectedAfterConnection.store(false, std::memory_order_release);
                            const bool wasReady = g_apSlotReady.exchange(true);
                            if (!wasReady)
                            {
                                QueueBridgeLog(
                                    SPF_LOG_INFO,
                                    "[AP SESSION] Connected to Archipelago slot"
                                );
                            }
                        }
                    }
                    else
                    {
                        const bool wasReady = g_apSlotReady.exchange(false);
                        const bool hadConnectedSlot =
                            g_apSlotEverConnected.load(std::memory_order_acquire);
                        if (hadConnectedSlot)
                        {
                            g_apServerDisconnectedAfterConnection.store(true, std::memory_order_release);
                        }
                        QueueBridgeLog(
                            SPF_LOG_WARN,
                            (wasReady || hadConnectedSlot)
                            ? "[AP SESSION] Archipelago slot disconnected"
                            : "[AP SESSION] Local bridge connected; waiting for an Archipelago slot"
                        );
                    }

                    QueueBridgeLog(
                        SPF_LOG_INFO,
                        "[AP TCP] Handshake accepted by Python"
                    );

                    continue;
                }

                if (messageType == "bridge_error")
                {
                    QueueBridgeLog(
                        SPF_LOG_ERROR,
                        "[AP TCP] Python rejected bridge handshake"
                    );

                    protocolRejected = true;
                    break;
                }

                if (messageType == "settings")
                {
                    ApplyCityDiscoveryRadiusFromMessage(line);
                    ApplyDeliveryLocationCountFromMessage(line);
                    ApplyLevelLocationCountFromMessage(line);
                    ApplyDeliveryCitiesGoalFromMessage(line);
                    ApplyDeliveryCitiesGoalCitiesFromMessage(line);
                    ApplyDeliveryCityCountingFromMessage(line);
                    ApplyPlayerNameFromMessage(line);
                    const std::string settingsSessionId = GetJsonStringField(line, "session_id");
                    if (!settingsSessionId.empty())
                    {
                        if (LoadPluginStateForSession(settingsSessionId))
                        {
                            g_apSlotEverConnected.store(true, std::memory_order_release);
                            g_apServerDisconnectedAfterConnection.store(false, std::memory_order_release);
                            const bool wasReady = g_apSlotReady.exchange(true);
                            if (!wasReady)
                            {
                                QueueBridgeLog(
                                    SPF_LOG_INFO,
                                    "[AP SESSION] Connected to Archipelago slot"
                                );
                            }
                        }
                        else
                        {
                            g_apSlotReady.store(false);
                            QueueBridgeLog(
                                SPF_LOG_ERROR,
                                "[AP SESSION] Slot settings received, but local session state could not be restored"
                            );
                        }
                    }
                    else
                    {
                        const bool wasReady = g_apSlotReady.exchange(false);
                        const bool hadConnectedSlot =
                            g_apSlotEverConnected.load(std::memory_order_acquire);
                        if (hadConnectedSlot)
                        {
                            g_apServerDisconnectedAfterConnection.store(true, std::memory_order_release);
                        }
                        if (wasReady || hadConnectedSlot)
                        {
                            QueueBridgeLog(
                                SPF_LOG_WARN,
                                "[AP SESSION] Disconnected from Archipelago slot"
                            );
                        }
                    }
                    continue;
                }

                if (messageType == "location_ack")
                {
                    HandleLocationAck(line);
                    continue;
                }

                if (messageType == "received_item")
                {
                    if (!HandleReceivedItem(line, socketHandle))
                    {
                        stopConnection = true;
                        break;
                    }

                    continue;
                }

                if (messageType == "pong")
                {
                    continue;
                }

                if (messageType == "goal_ack")
                {
                    const std::string eventId = GetJsonStringField(line, "event_id");
                    bool accepted = false;
                    if (eventId == DELIVERY_CITY_GOAL_EVENT_ID &&
                        GetJsonBoolField(line, "accepted", accepted) && accepted)
                    {
                        g_deliveryCityGoalCompletionPending.store(false, std::memory_order_release);
                        QueueBridgeLog(
                            SPF_LOG_INFO,
                            "[AP GOAL] Python acknowledged delivery-city goal completion"
                        );
                    }
                    else
                    {
                        QueueBridgeLog(
                            SPF_LOG_WARN,
                            "[AP GOAL] Goal acknowledgement was invalid or rejected; retry remains pending"
                        );
                    }
                    continue;
                }

                // Les messages inconnus sont ignorés afin de conserver
                // la compatibilité avec les extensions futures du protocole.
            }

            if (protocolRejected || stopConnection)
                break;

            if (handshakeCompleted &&
                (!SendPendingBridgeLogs(socketHandle) ||
                    !SendPendingLocationChecks(socketHandle)))
            {
                break;
            }
        }

        g_bridgeConnected.store(false);
        g_apSlotReady.store(false, std::memory_order_release);

        closesocket(socketHandle);

        if (!g_bridgeStop.load())
        {
            QueueBridgeLog(
                SPF_LOG_WARN,
                handshakeCompleted
                ? "[AP TCP] Python connection lost; reconnecting"
                : "[AP TCP] Connection closed before handshake; reconnecting"
            );

            WaitForBridgeRetry();
        }
    }

    g_bridgeConnected.store(false);
    g_apSlotReady.store(false, std::memory_order_release);

    WSACleanup();

    QueueBridgeLog(
        SPF_LOG_INFO,
        "[AP TCP] Bridge worker stopped"
    );
}

// ------------------------------------------------------------
// START
// ------------------------------------------------------------

static void StartArchipelagoBridge()
{
    if (g_bridgeThread.joinable())
        return;

    g_bridgeStop.store(false);

    try
    {
        g_bridgeThread = std::thread(
            ArchipelagoBridgeWorker
        );
    }
    catch (const std::exception&)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP TCP] Failed to start bridge thread"
        );
    }
}

// ------------------------------------------------------------
// STOP
// ------------------------------------------------------------

static void StopArchipelagoBridge()
{
    g_bridgeStop.store(true);

    g_bridgeWaitCv.notify_all();

    if (g_bridgeThread.joinable())
        g_bridgeThread.join();

    g_bridgeConnected.store(false);
    g_apSlotReady.store(false, std::memory_order_release);
}

// ============================================================
// QUICK JOBS PROGRESSION
// ============================================================

// Les compteurs de progression sont déclarés dans GLOBAL STATE.
// Cette section contient les opérations métier associées.

// ============================================================
// QUICK JOBS DISPLAY LIMIT
// ============================================================

static void SetQuickJobsDisplayLimit(int64_t newLimit)
{
    if (newLimit < 0)
        newLimit = 0;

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
// PROGRESSION CALCULATION
// ============================================================

// À appeler avec g_progressMutex verrouillé.
//
// IMPORTANT : un déblocage temporaire est consommé uniquement après avoir
// confirmé une sélection Quick Job ([job selection] dans le GameLog) et le
// démarrage correspondant de la mission (transition on_job false -> true).
// Le total représente les accès encore utilisables : permanents + temporaires
// non encore consommés par une sélection Quick Job confirmée.
//
// Exemple : 1 permanent + 1 temporaire disponible = limite 2.
// Après démarrage du Quick Job confirmé : 1 permanent + 0 temporaire = 1.

static int64_t CalculateQuickJobsLimitLocked()
{
    int64_t total =
        g_permanentQuickJobs +
        g_temporaryQuickJobsAvailable;

    if (total < 0)
        total = 0;

    if (total > MAX_QUICK_JOBS)
        total = MAX_QUICK_JOBS;

    return total;
}

// ============================================================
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

static bool RefreshActiveJobConstantsSnapshot()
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

// Le GameLog callback ne fait qu'enregistrer l'horodatage du marqueur exact
// émis lors de la sélection d'une offre Quick Job.
static void OnQuickJobGameLogLine(const char* message, void* /*userData*/)
{
    if (!g_acceptQuickJobLogEvents.load(std::memory_order_acquire) || !message)
        return;

    // Ce marqueur a été observé lors de la sélection d'une offre Quick Job.
    // Ne pas se baser sur un simple changement de SPF_JobData::on_job.
    if (!std::strstr(message, "[job selection]"))
        return;

    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_quickJobEventMutex);
    g_pendingQuickJobSelections.push_back(now);

    while (g_pendingQuickJobSelections.size() > MAX_PENDING_QUICK_JOB_EVENTS)
        g_pendingQuickJobSelections.pop_front();
}

static void RegisterQuickJobSelectionLogCallback(const SPF_Core_API* coreAPI)
{
    if (!coreAPI || !coreAPI->gamelog)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] SPF GameLog API unavailable; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_gameLogAPI = coreAPI->gamelog;
    if (!g_gameLogAPI->GLog_GetContext || !g_gameLogAPI->GLog_RegisterCallback)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] SPF GameLog API is missing required functions; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_gameLogContext = g_gameLogAPI->GLog_GetContext(PLUGIN_NAME);
    if (!g_gameLogContext)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] Could not get SPF GameLog context; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_gameLogSubscription = g_gameLogAPI->GLog_RegisterCallback(
        g_gameLogContext,
        OnQuickJobGameLogLine,
        nullptr
    );

    if (!g_gameLogSubscription)
    {
        LogMessage(SPF_LOG_WARN,
            "[QJ JOB] Could not register GameLog callback; temporary Quick Jobs will not be consumed automatically");
        return;
    }

    g_acceptQuickJobLogEvents.store(true, std::memory_order_release);
    LogMessage(SPF_LOG_INFO,
        "[QJ JOB] GameLog callback registered; waiting for '[job selection]' before consuming temporary Quick Jobs");
}

// Le callback GameLog et la télémétrie peuvent arriver dans un ordre différent.
// On met donc en file les débuts de mission et les sélections, puis on les
// associe dans OnUpdate uniquement s'ils sont espacés de cinq secondes au plus.
static void QueueMissionStartForQuickJobMatching()
{
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_quickJobEventMutex);
    g_pendingMissionStarts.push_back(now);

    while (g_pendingMissionStarts.size() > MAX_PENDING_QUICK_JOB_EVENTS)
        g_pendingMissionStarts.pop_front();
}

static void ProcessPendingQuickJobConsumptions()
{
    const auto now = std::chrono::steady_clock::now();
    bool hasConfirmedQuickJobStart = false;

    {
        std::lock_guard<std::mutex> lock(g_quickJobEventMutex);

        while (!g_pendingQuickJobSelections.empty() &&
            now - g_pendingQuickJobSelections.front() > QUICK_JOB_EVENT_MATCH_WINDOW)
        {
            g_pendingQuickJobSelections.pop_front();
        }

        while (!g_pendingMissionStarts.empty() &&
            now - g_pendingMissionStarts.front() > QUICK_JOB_EVENT_MATCH_WINDOW)
        {
            g_pendingMissionStarts.pop_front();
        }

        for (auto selection = g_pendingQuickJobSelections.begin();
            selection != g_pendingQuickJobSelections.end();
            ++selection)
        {
            bool matchedThisSelection = false;

            for (auto start = g_pendingMissionStarts.begin();
                start != g_pendingMissionStarts.end();
                ++start)
            {
                const auto difference = (*selection > *start)
                    ? (*selection - *start)
                    : (*start - *selection);

                if (difference <= QUICK_JOB_EVENT_MATCH_WINDOW)
                {
                    g_pendingMissionStarts.erase(start);
                    g_pendingQuickJobSelections.erase(selection);
                    hasConfirmedQuickJobStart = true;
                    matchedThisSelection = true;
                    break;
                }
            }

            if (matchedThisSelection)
                break; // Do not advance an iterator that was just erased.
        }
    }

    if (!hasConfirmedQuickJobStart)
        return;

    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;
    int64_t newLimit = 0;
    bool consumed = false;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        if (g_temporaryQuickJobsAvailable > 0)
        {
            --g_temporaryQuickJobsAvailable;
            consumed = true;
        }

        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
        newLimit = CalculateQuickJobsLimitLocked();
    }

    if (!consumed)
        return;

    SetQuickJobsDisplayLimit(newLimit);

    if (!SavePluginState())
    {
        LogMessage(SPF_LOG_WARN,
            "[AP STATE] Could not persist confirmed temporary Quick Job consumption");
    }

    char buffer[288];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ JOB] Temporary Quick Job consumed | ConfirmedBy=GameLog+on_job | Permanent=%lld | TemporaryAvailable=%lld | DisplayLimit=%lld",
        static_cast<long long>(permanentCount),
        static_cast<long long>(temporaryCount),
        static_cast<long long>(newLimit)
    );
    LogMessage(SPF_LOG_INFO, buffer);
}

// Cette fonction observe les changements d'état de mission, mais ne consomme
// plus de jeton temporaire à elle seule : on_job est commun à plusieurs marchés.
static void HandleJobStateChange(bool currentOnJob, const char* source)
{
    bool firstState = false;
    bool jobStarted = false;
    bool jobEnded = false;

    int64_t newLimit = 0;
    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // Le tout premier état sert uniquement de référence.
        // Cela évite de traiter une mission déjà active comme une nouvelle sélection.
        if (!g_jobStateInitialized)
        {
            g_jobStateInitialized = true;
            g_previousOnJob = currentOnJob;
            firstState = true;
        }
        else if (currentOnJob != g_previousOnJob)
        {
            jobStarted = (!g_previousOnJob && currentOnJob);
            jobEnded = (g_previousOnJob && !currentOnJob);
            g_previousOnJob = currentOnJob;
        }

        newLimit = CalculateQuickJobsLimitLocked();
        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
    }

    if (firstState)
    {
        char buffer[192];
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Initial job state | on_job=%s | source=%s",
            currentOnJob ? "true" : "false",
            source ? source : "unknown"
        );
        LogMessage(SPF_LOG_INFO, buffer);
        return;
    }

    if (!jobStarted && !jobEnded)
        return;

    if (jobStarted)
    {
        QueueMissionStartForQuickJobMatching();

        if (!RefreshActiveJobConstantsSnapshot())
        {
            LogMessage(SPF_LOG_WARN,
                "[DELIVERY CITY] Could not snapshot SPF job source/destination at mission start");
        }
    }

    char buffer[320];

    if (jobStarted)
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Mission started | TemporaryAvailable=%lld | DisplayLimit=%lld | Source=%s | awaiting Quick Job selection confirmation",
            static_cast<long long>(temporaryCount),
            static_cast<long long>(newLimit),
            source ? source : "unknown"
        );
    }
    else
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Mission ended | Permanent=%lld | "
            "TemporaryAvailable=%lld | DisplayLimit=%lld | Source=%s",
            static_cast<long long>(permanentCount),
            static_cast<long long>(temporaryCount),
            static_cast<long long>(newLimit),
            source ? source : "unknown"
        );
    }

    LogMessage(SPF_LOG_INFO, buffer);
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
// LEVEL PROGRESSION - LEVEL CHANGE CALLBACK DETOUR
// Target: FUN_1404aed60 (RVA 0x004AED60)
//
// FUN_1404aecf0 calculates the old and new levels and calls this function
// only when they differ. The second argument is the newly calculated level.
// Keep the original game function intact; the detour queues AP level checks.
// ============================================================

static void __fastcall Detour_LevelChanged(
    void* playerContext,
    int32_t newLevel
)
{
    if (!o_LevelChanged)
        return;

    // Preserve all vanilla behavior before updating Archipelago state.
    o_LevelChanged(playerContext, newLevel);

    // Enable skill warnings as soon as ETS2 reports a transition into level 1 or higher.
    if (newLevel >= 1 &&
        g_gameWorldReady.load(std::memory_order_acquire))
    {
        const bool wasAlreadyArmed =
            g_skillBlockWarningArmed.exchange(true, std::memory_order_acq_rel);

        if (!wasAlreadyArmed)
        {
            char buffer[192]{};
            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL BLOCK] Warning armed after in-world level-up | NewLevel=%d",
                newLevel
            );
            LogMessage(SPF_LOG_INFO, buffer);
        }
    }

    QueueLevelLocationChecks(newLevel);
}

static void RegisterLevelChangedHook(const SPF_Core_API* coreAPI)
{
    if (g_levelChangedHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[LEVEL HOOK] SPF Hooks API unavailable");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;
    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[LEVEL HOOK] Required hook functions unavailable");
        return;
    }

    const uintptr_t match =
        hooks->Hook_FindPattern(LEVEL_CHANGED_SIGNATURE);

    if (!match)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[LEVEL HOOK] FUN_1404aed60 signature not found"
        );
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart = hooks->Hook_GetFunctionStart(match);
        if (functionStart != match)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[LEVEL HOOK] Signature did not resolve to function start"
            );
            return;
        }
    }

    o_LevelChanged = nullptr;
    g_levelChangedHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "Player_Level_Changed",
        "Progression - Detect Level Changes",
        reinterpret_cast<void*>(&Detour_LevelChanged),
        reinterpret_cast<void**>(&o_LevelChanged),
        LEVEL_CHANGED_SIGNATURE,
        true
    );

    if (g_levelChangedHook && o_LevelChanged)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[LEVEL HOOK] Registered FUN_1404aed60 | Original function preserved | Archipelago level checks enabled"
        );
    }
    else
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[LEVEL HOOK] Registration failed or original function unavailable"
        );
    }
}

// ============================================================
// QUICK JOBS - ROW UPDATE DETOUR
//
// Hook positionné sur FUN_140fc3a90.
//
// Objectif :
// - Lire le nombre réel d'entrées disponibles.
// - Appliquer temporairement la limite calculée.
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

    const uintptr_t base = reinterpret_cast<uintptr_t>(param1);

    // Compteur d'entrées : param1 + 0x2B0.
    const uintptr_t countAddress = base + 0x2B0;

    int64_t originalCount = -1;

    if (!ReadMemoryInt64(hooks, countAddress, originalCount))
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Vérification de cohérence.
    if (originalCount < 0 || originalCount > MAX_QUICK_JOBS)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Récupération de la limite dynamique.
    int64_t requestedLimit = g_quickJobsDisplayLimit.load();

    if (requestedLimit < 0)
        requestedLimit = 0;

    if (requestedLimit > MAX_QUICK_JOBS)
        requestedLimit = MAX_QUICK_JOBS;

    // Ne jamais afficher plus d'offres que celles générées par le jeu.
    const int64_t effectiveCount =
        (originalCount < requestedLimit) ? originalCount : requestedLimit;

    // Aucune modification nécessaire.
    if (effectiveCount >= originalCount)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    auto* countPointer =
        reinterpret_cast<volatile int64_t*>(countAddress);

    // Application temporaire de la limite.
    *countPointer = effectiveCount;

    // Appel de la fonction originale.
    o_QuickJobsRowUpdate(param1, param2);

    // Restauration du compteur original.
    *countPointer = originalCount;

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

static void RegisterQuickJobsRowHook(const SPF_Core_API* coreAPI)
{
    if (g_quickJobsRowHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Hooks API unavailable");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Missing API functions");
        return;
    }

    const uintptr_t match = hooks->Hook_FindPattern(QUICK_JOBS_ROW_SIGNATURE);

    if (match == 0)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Signature not found");
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart = hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Invalid function start");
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
// SKILLS - APPLY REQUEST HOOK (OBSERVATION ONLY)
// Target: FUN_14111b530
// RVA: 0x0111B530
// ============================================================

static void __fastcall Detour_SkillsApplyRequest(
    void* skillScreen,
    char requestConfirmation)
{
    static std::atomic<uint64_t> callCount{ 0 };

    const uint64_t currentCall =
        callCount.fetch_add(1, std::memory_order_relaxed) + 1;

    char buffer[256]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL HOOK] FUN_14111b530 called | Call=%llu | this=%p | param2=%d",
        static_cast<unsigned long long>(currentCall),
        skillScreen,
        static_cast<int>(requestConfirmation)
    );

    LogMessage(SPF_LOG_INFO, buffer);

    // Diagnostic uniquement lors de la validation.
    if (requestConfirmation == 0)
    {
        TraceSkillApplyTargets(skillScreen);
        TraceSkillStateGetters();
    }

    if (o_SkillsApplyRequest)
        o_SkillsApplyRequest(skillScreen, requestConfirmation);
}

// ============================================================
// SKILLS - VANILLA ALLOCATION BLOCKING
//
// FUN_1408153B0: numeric skill progression.
// FUN_140815650: ADR / bit-flag skill progression.
//
// Both functions return a success flag in AL. Returning 0 without
// calling the original function rejects the requested change before
// either the pending skill value or available skill points are changed.
// ============================================================

static __declspec(noinline) uint8_t __fastcall Detour_SkillNumericChange(
    void* skill,
    int32_t* availablePoints,
    int32_t requestedLevel)
{
    const uintptr_t callerAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
    QueueSkillBlockWarningIfEligible("numeric", callerAddress);

    static std::atomic<uint64_t> callCount{ 0 };
    const uint64_t call =
        callCount.fetch_add(1, std::memory_order_relaxed) + 1;

    if (call <= 30)
    {
        const uintptr_t gameBase = reinterpret_cast<uintptr_t>(
            GetModuleHandleW(nullptr)
            );
        const uintptr_t callerRva =
            callerAddress >= gameBase ? callerAddress - gameBase : 0;

        char buffer[384]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL BLOCK] Numeric allocation denied | Call=%llu | CallerRVA=0x%llX | Object=%p | PointsPtr=%p | RequestedLevel=%d",
            static_cast<unsigned long long>(call),
            static_cast<unsigned long long>(callerRva),
            skill,
            availablePoints,
            requestedLevel
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    // Deliberately do not call o_SkillNumericChange.
    // The original function writes skill +0x14 and subtracts from *availablePoints.
    return 0;
}

static __declspec(noinline) uint8_t __fastcall Detour_SkillFlagToggle(
    void* skill,
    int32_t* availablePoints,
    uint32_t optionIndex)
{
    const uintptr_t callerAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
    QueueSkillBlockWarningIfEligible("flag", callerAddress);

    static std::atomic<uint64_t> callCount{ 0 };
    const uint64_t call =
        callCount.fetch_add(1, std::memory_order_relaxed) + 1;

    if (call <= 30)
    {
        const uintptr_t gameBase = reinterpret_cast<uintptr_t>(
            GetModuleHandleW(nullptr)
            );
        const uintptr_t callerRva =
            callerAddress >= gameBase ? callerAddress - gameBase : 0;

        char buffer[384]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL BLOCK] Flag allocation denied | Call=%llu | CallerRVA=0x%llX | Object=%p | PointsPtr=%p | Option=%u",
            static_cast<unsigned long long>(call),
            static_cast<unsigned long long>(callerRva),
            skill,
            availablePoints,
            optionIndex
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    // Deliberately do not call o_SkillFlagToggle.
    // The original function changes the pending bitmask and skill-point counter.
    return 0;
}

static bool IsSkillHookTargetValid(
    const SPF_Hooks_API* hooks,
    uintptr_t match,
    const char* hookLabel)
{
    if (!match)
    {
        char buffer[192]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[SKILL BLOCK] %s signature not found",
            hookLabel
        );
        LogMessage(SPF_LOG_ERROR, buffer);
        return false;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart =
            hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            char buffer[224]{};
            std::snprintf(
                buffer,
                sizeof(buffer),
                "[SKILL BLOCK] %s signature did not resolve to function start",
                hookLabel
            );
            LogMessage(SPF_LOG_ERROR, buffer);
            return false;
        }
    }

    return true;
}

static void RegisterSkillMutationHooks(const SPF_Core_API* coreAPI)
{
    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL BLOCK] SPF Hooks API unavailable"
        );
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;
    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL BLOCK] Required SPF hook functions unavailable"
        );
        return;
    }

    // ========================================================
    // NUMERIC SKILLS: FUN_1408153B0 (RVA 0x008153B0)
    // ========================================================

    if (!g_skillNumericChangeHook)
    {
        const uintptr_t match =
            hooks->Hook_FindPattern(SKILL_NUMERIC_CHANGE_SIGNATURE);

        if (IsSkillHookTargetValid(hooks, match, "Numeric skill"))
        {
            o_SkillNumericChange = nullptr;
            g_skillNumericChangeHook = hooks->Hook_Register(
                PLUGIN_NAME,
                "Skill_Numeric_Change",
                "Skills - Block Vanilla Numeric Allocation",
                reinterpret_cast<void*>(&Detour_SkillNumericChange),
                reinterpret_cast<void**>(&o_SkillNumericChange),
                SKILL_NUMERIC_CHANGE_SIGNATURE,
                true
            );

            if (g_skillNumericChangeHook)
            {
                LogMessage(
                    SPF_LOG_INFO,
                    "[SKILL BLOCK] Numeric skill hook registered | Vanilla allocation blocked"
                );
            }
            else
            {
                LogMessage(
                    SPF_LOG_ERROR,
                    "[SKILL BLOCK] Numeric skill hook registration failed"
                );
            }
        }
    }
    else
    {
        LogMessage(
            SPF_LOG_INFO,
            "[SKILL BLOCK] Numeric skill hook already registered"
        );
    }

    // ========================================================
    // ADR / FLAG SKILLS: FUN_140815650 (RVA 0x00815650)
    // ========================================================

    if (!g_skillFlagToggleHook)
    {
        const uintptr_t match =
            hooks->Hook_FindPattern(SKILL_FLAG_TOGGLE_SIGNATURE);

        if (IsSkillHookTargetValid(hooks, match, "Flag skill"))
        {
            o_SkillFlagToggle = nullptr;
            g_skillFlagToggleHook = hooks->Hook_Register(
                PLUGIN_NAME,
                "Skill_Flag_Toggle",
                "Skills - Block Vanilla Flag Allocation",
                reinterpret_cast<void*>(&Detour_SkillFlagToggle),
                reinterpret_cast<void**>(&o_SkillFlagToggle),
                SKILL_FLAG_TOGGLE_SIGNATURE,
                true
            );

            if (g_skillFlagToggleHook)
            {
                LogMessage(
                    SPF_LOG_INFO,
                    "[SKILL BLOCK] Flag skill hook registered | Vanilla allocation blocked"
                );
            }
            else
            {
                LogMessage(
                    SPF_LOG_ERROR,
                    "[SKILL BLOCK] Flag skill hook registration failed"
                );
            }
        }
    }
    else
    {
        LogMessage(
            SPF_LOG_INFO,
            "[SKILL BLOCK] Flag skill hook already registered"
        );
    }
}

static void RegisterSkillsApplyRequestHook(
    const SPF_Core_API* coreAPI
)
{
    if (g_skillsApplyRequestHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] SPF Hooks API unavailable"
        );
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] Required hook functions unavailable"
        );
        return;
    }

    // Vérifier que la signature correspond au début d'une fonction.
    const uintptr_t match =
        hooks->Hook_FindPattern(SKILLS_APPLY_REQUEST_SIGNATURE);

    if (match == 0)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] FUN_14111b530 signature not found"
        );
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart =
            hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[SKILL HOOK] Signature did not resolve to function start"
            );
            return;
        }
    }

    g_skillsApplyRequestHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "Skills_Apply_Request",
        "Skills - Apply Request Observation",
        reinterpret_cast<void*>(&Detour_SkillsApplyRequest),
        reinterpret_cast<void**>(&o_SkillsApplyRequest),
        SKILLS_APPLY_REQUEST_SIGNATURE,
        true
    );

    if (g_skillsApplyRequestHook && o_SkillsApplyRequest)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[SKILL HOOK] Registration successful | Target=FUN_14111b530"
        );
    }
    else
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[SKILL HOOK] Registration failed or original function unavailable"
        );
    }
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
    //FlushBridgeLogs();
    if (!event_id || !data)
        return;

    if (std::strcmp(event_id, "job.delivered") != 0)
        return;

    // Une livraison terminée déclenche le check de livraison habituel.
    QueueDeliveryLocationCheck();

    SPF_JobConstants deliveredJob{};
    bool haveDeliveredJobConstants = false;
    {
        std::lock_guard<std::mutex> lock(g_jobConstantsMutex);
        if (g_activeJobConstantsValid)
        {
            deliveredJob = g_activeJobConstants;
            haveDeliveredJobConstants = true;
        }
    }

    // Fallback au snapshot direct si le callback des constantes n'a pas encore fourni de données.
    if (!haveDeliveredJobConstants)
    {
        haveDeliveredJobConstants = RefreshActiveJobConstantsSnapshot();
        if (haveDeliveredJobConstants)
        {
            std::lock_guard<std::mutex> lock(g_jobConstantsMutex);
            deliveredJob = g_activeJobConstants;
        }
    }

    if (haveDeliveredJobConstants)
    {
        QueueDeliveryCityLocationChecks(deliveredJob);
    }
    else
    {
        LogMessage(SPF_LOG_WARN,
            "[DELIVERY CITY] No SPF_JobConstants snapshot available for this completed delivery");
    }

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
// ARCHIPELAGO - PENDING TRUCK REWARDS
// ============================================================

// Appelée depuis OnUpdate(), donc depuis la boucle principale SPF/jeu.
// Le thread TCP ne touche jamais directement à l'API GameConsole.
static void ProcessPendingTruckRewards()
{
    static auto nextAttempt = (std::chrono::steady_clock::time_point::min)();
    static bool cheatEnableRequested = false;
    static bool apiWarningLogged = false;
    // Non-empty after "cheat truck" has been accepted. Keep the reward queued
    // until the subsequent profile save command is also accepted.
    static std::string truckCommandDispatchedFor;

    const auto now = std::chrono::steady_clock::now();

    if (!g_gameWorldReady.load())
        return;

    if (now < nextAttempt)
        return;

    std::string truckId;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // An initial gameplay snapshot must exist. Never run truck commands
        // while a delivery/job is active.
        if (!g_jobStateInitialized || g_previousOnJob || g_pendingTruckRewards.empty())
        {
            if (g_pendingTruckRewards.empty())
                truckCommandDispatchedFor.clear();
            return;
        }

        truckId = g_pendingTruckRewards.front();
    }

    // If the pending head changed (for example after a slot/session switch),
    // discard the previous dispatch stage and start with the new reward.
    if (!truckCommandDispatchedFor.empty() && truckCommandDispatchedFor != truckId)
        truckCommandDispatchedFor.clear();

    const SPF_GameConsole_API* console =
        g_coreAPI ? g_coreAPI->console : nullptr;

    if (!console || !console->GCon_ExecuteCommandEx ||
        (!console->GCon_IsCheatsEnabled || !console->GCon_EnableCheats))
    {
        if (!apiWarningLogged)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP TRUCK] GameConsole API or required functions unavailable; reward remains queued"
            );
            apiWarningLogged = true;
        }

        nextAttempt = now + std::chrono::seconds(5);
        return;
    }

    apiWarningLogged = false;

    // Stage 1: apply the truck reward. Enabling developer cheats is needed
    // only for this command, not for the regular save command in stage 2.
    if (truckCommandDispatchedFor != truckId)
    {
        // The command "cheat truck" requires g_developer > 0.
        if (!console->GCon_IsCheatsEnabled())
        {
            if (!cheatEnableRequested)
            {
                console->GCon_EnableCheats();
                cheatEnableRequested = true;

                LogMessage(
                    SPF_LOG_INFO,
                    "[AP TRUCK] Developer cheats requested; waiting before dispatching truck reward"
                );
            }

            nextAttempt = now + std::chrono::seconds(1);
            return;
        }

        cheatEnableRequested = false;

        const std::string command = "cheat truck " + truckId;
        char errorBuffer[512]{};

        const int accepted = console->GCon_ExecuteCommandEx(
            command.c_str(),
            errorBuffer,
            static_cast<int>(sizeof(errorBuffer))
        );

        if (!accepted)
        {
            char logBuffer[768];
            std::snprintf(
                logBuffer,
                sizeof(logBuffer),
                "[AP TRUCK] Command rejected; reward kept in queue | Command=%s | Reason=%s",
                command.c_str(),
                errorBuffer[0] ? errorBuffer : "No rejection reason supplied"
            );

            LogMessage(SPF_LOG_WARN, logBuffer);
            nextAttempt = now + std::chrono::seconds(5);
            return;
        }

        // Do not remove the reward yet. The cheat command may have changed the
        // active truck/profile state, so explicitly save the game before ACKing
        // completion in the plugin's durable queue.
        truckCommandDispatchedFor = truckId;
        nextAttempt = now + std::chrono::seconds(2);

        char logBuffer[384];
        std::snprintf(
            logBuffer,
            sizeof(logBuffer),
            "[AP TRUCK] Truck command accepted; profile save scheduled | Truck=%s",
            truckId.c_str()
        );
        LogMessage(SPF_LOG_INFO, logBuffer);
        return;
    }

    // Stage 2: force an ETS2 profile save after the truck command has had time
    // to execute. The queue remains durable until this command is accepted.
    char saveErrorBuffer[512]{};
    const int saveAccepted = console->GCon_ExecuteCommandEx(
        "save",
        saveErrorBuffer,
        static_cast<int>(sizeof(saveErrorBuffer))
    );

    if (!saveAccepted)
    {
        char logBuffer[768];
        std::snprintf(
            logBuffer,
            sizeof(logBuffer),
            "[AP TRUCK] Profile save command rejected; truck reward remains queued | Truck=%s | Reason=%s",
            truckId.c_str(),
            saveErrorBuffer[0] ? saveErrorBuffer : "No rejection reason supplied"
        );
        LogMessage(SPF_LOG_WARN, logBuffer);
        nextAttempt = now + std::chrono::seconds(5);
        return;
    }

    // Both commands were accepted. Remove the reward and persist the updated
    // queue. If the plugin-state write fails, put it back and retry the save;
    // never silently forget a truck reward.
    size_t remaining = 0;
    bool removed = false;
    bool pluginStateSaved = false;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        if (!g_pendingTruckRewards.empty() &&
            g_pendingTruckRewards.front() == truckId)
        {
            g_pendingTruckRewards.pop_front();
            removed = true;
            remaining = g_pendingTruckRewards.size();

            pluginStateSaved = SavePluginStateLocked();
            if (!pluginStateSaved)
            {
                g_pendingTruckRewards.push_front(truckId);
                remaining = g_pendingTruckRewards.size();
            }
        }
    }

    if (!pluginStateSaved)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP TRUCK] ETS2 save command accepted, but plugin queue could not be saved; reward remains queued"
        );
        nextAttempt = now + std::chrono::seconds(5);
        return;
    }

    if (removed)
    {
        char logBuffer[448];
        std::snprintf(
            logBuffer,
            sizeof(logBuffer),
            "[AP TRUCK] Truck reward applied and profile save accepted | Truck=%s | PendingRemaining=%llu",
            truckId.c_str(),
            static_cast<unsigned long long>(remaining)
        );
        LogMessage(SPF_LOG_INFO, logBuffer);
    }

    truckCommandDispatchedFor.clear();
    // Avoid dispatching multiple rewards in the same frame.
    nextAttempt = now + std::chrono::milliseconds(750);
}

// ============================================================
// ARCHIPELAGO - SKILL UPGRADE RECONCILIATION
// ============================================================
// The six objects in group 0 were observed in the skill-screen collection.
// Their current value is at +0x10, their pending value at +0x14, and vtable
// method +0x68 commits pending -> current (FUN_140815480).
//
// The five first objects are numeric skills. The sixth is ADR: its value is a
// bitmask and one AP item unlocks the next low-order option bit.
//
// The desired counters are saved before item_ack. Reconciliation is therefore
// idempotent: if ETS2 memory is changed but the process exits before the next
// plugin save, the same target is safely applied again on the next load.
static void ProcessPendingSkillUpgrades()
{
    if (!g_skillRefreshRequested.exchange(false, std::memory_order_acq_rel))
        return;

    static auto nextAttemptAt =
        (std::chrono::steady_clock::time_point::min)();
    const auto now = std::chrono::steady_clock::now();
    const auto scheduleRetry = [&]()
        {
            nextAttemptAt = now + std::chrono::seconds(1);
            g_skillRefreshRequested.store(true, std::memory_order_release);
        };

    if (now < nextAttemptAt)
    {
        g_skillRefreshRequested.store(true, std::memory_order_release);
        return;
    }

    if (!g_gameWorldReady.load(std::memory_order_acquire) ||
        !g_apSlotReady.load(std::memory_order_acquire))
    {
        scheduleRetry();
        return;
    }

    uint32_t targetCounts[6]{};
    uint32_t baseValues[6]{};
    bool baseValuesInitialized = false;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        for (size_t i = 0; i < 6; ++i)
        {
            targetCounts[i] = (std::min)(g_skillUpgradeCounts[i], MAX_SKILL_UPGRADES_PER_CATEGORY);
            baseValues[i] = g_skillBaseValues[i];
        }
        baseValuesInitialized = g_skillBaseValuesInitialized;
    }

    bool hasAnyReward = false;
    for (uint32_t count : targetCounts)
        hasAnyReward = hasAnyReward || count != 0;

    if (!hasAnyReward)
        return;

    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!gameBase)
    {
        scheduleRetry();
        return;
    }

    // Ghidra: DAT_1430ACAA0 with image base 0x140000000.
    constexpr uintptr_t GLOBAL_SKILL_STATE_RVA = 0x030ACAA0;
    constexpr uintptr_t SKILL_GROUP_0_OFFSET = 0x7B8;
    constexpr uintptr_t SKILL_OBJECTS_OFFSET = 0x10;
    constexpr uintptr_t SKILL_OBJECT_STRIDE = 0x18;
    constexpr uintptr_t SKILL_APPLY_VTABLE_OFFSET = 0x68;
    constexpr uintptr_t SKILL_APPLY_FUNCTION_RVA = 0x00815480;
    constexpr uintptr_t REFRESH_SKILL_SNAPSHOT_RVA = 0x004AF020;

    const uintptr_t globalAddress = gameBase + GLOBAL_SKILL_STATE_RVA;
    if (!IsReadableRange(globalAddress, sizeof(uintptr_t)))
    {
        scheduleRetry();
        return;
    }

    const uintptr_t state = *reinterpret_cast<const uintptr_t*>(globalAddress);
    if (!state || !IsReadableRange(state + SKILL_GROUP_0_OFFSET, sizeof(uintptr_t)))
    {
        scheduleRetry();
        return;
    }

    const uintptr_t group = *reinterpret_cast<const uintptr_t*>(state + SKILL_GROUP_0_OFFSET);
    if (!group)
    {
        scheduleRetry();
        return;
    }

    // Capture the profile's initial values once, before the first AP mutation.
    // Persist this baseline first so a crash after a skill write cannot cause
    // the same received item to be added twice on the next launch.
    if (!baseValuesInitialized)
    {
        uint32_t capturedBaseValues[6]{};
        for (size_t skillIndex = 0; skillIndex < 6; ++skillIndex)
        {
            const uintptr_t object =
                group + SKILL_OBJECTS_OFFSET + (skillIndex * SKILL_OBJECT_STRIDE);
            if (!IsReadableRange(object, 0x18))
            {
                scheduleRetry();
                return;
            }
            capturedBaseValues[skillIndex] =
                *reinterpret_cast<const uint32_t*>(object + 0x10);
        }

        bool baselineSaved = true;
        {
            std::lock_guard<std::mutex> lock(g_progressMutex);
            if (!g_skillBaseValuesInitialized)
            {
                for (size_t i = 0; i < 6; ++i)
                    g_skillBaseValues[i] = capturedBaseValues[i];
                g_skillBaseValuesInitialized = true;
                baselineSaved = SavePluginStateLocked();
                if (!baselineSaved)
                {
                    g_skillBaseValuesInitialized = false;
                    for (size_t i = 0; i < 6; ++i)
                        g_skillBaseValues[i] = 0;
                }
            }

            for (size_t i = 0; i < 6; ++i)
                baseValues[i] = g_skillBaseValues[i];
            baseValuesInitialized = g_skillBaseValuesInitialized;
        }

        if (!baselineSaved || !baseValuesInitialized)
        {
            LogMessage(SPF_LOG_ERROR, "[AP SKILL] Could not persist initial skill baseline; retrying");
            scheduleRetry();
            return;
        }

        LogMessage(SPF_LOG_INFO, "[AP SKILL] Initial profile skill values captured for additive AP upgrades");
    }

    const uintptr_t expectedApplyAddress = gameBase + SKILL_APPLY_FUNCTION_RVA;
    static constexpr const char* SKILL_DISPLAY_NAMES[] = {
        "Long Distance",
        "High Value Cargo",
        "Fragile Cargo",
        "Just-in-Time Delivery",
        "Eco Driving",
        "ADR"
    };

    bool changedAny = false;
    bool retryNeeded = false;

    for (size_t skillIndex = 0; skillIndex < 6; ++skillIndex)
    {
        const uint32_t desiredCount = targetCounts[skillIndex];
        if (desiredCount == 0)
            continue;

        const uintptr_t object =
            group + SKILL_OBJECTS_OFFSET + (skillIndex * SKILL_OBJECT_STRIDE);

        if (!IsReadableRange(object, 0x18))
        {
            retryNeeded = true;
            continue;
        }

        const uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
        if (!vtable || !IsReadableRange(vtable + SKILL_APPLY_VTABLE_OFFSET, sizeof(uintptr_t)))
        {
            retryNeeded = true;
            continue;
        }

        const uintptr_t applyAddress =
            *reinterpret_cast<const uintptr_t*>(vtable + SKILL_APPLY_VTABLE_OFFSET);

        // Refuse to call an unexpected vtable target. This confirms that the
        // plugin is still looking at the function identified in the current
        // Ghidra analysis instead of an unrelated method after a game update.
        if (applyAddress != expectedApplyAddress || !IsExecutableAddress(applyAddress))
        {
            retryNeeded = true;
            continue;
        }

        uint32_t currentValue = *reinterpret_cast<const uint32_t*>(object + 0x10);
        uint32_t desiredValue = desiredCount;

        if (skillIndex == 5)
        {
            // ADR is a six-option bitmask. Starting from the captured profile
            // mask, each AP item unlocks the next still-locked option.
            desiredValue = baseValues[skillIndex];
            uint32_t remainingUnlocks = desiredCount;
            for (uint32_t bit = 0; bit < 6 && remainingUnlocks > 0; ++bit)
            {
                const uint32_t bitMask = 1u << bit;
                if ((desiredValue & bitMask) == 0)
                {
                    desiredValue |= bitMask;
                    --remainingUnlocks;
                }
            }

            // Preserve any additional flags already enabled in the live profile.
            desiredValue |= currentValue;
        }
        else
        {
            // Numeric skill rewards are additive to the saved profile baseline.
            desiredValue = (std::min)(6u, baseValues[skillIndex] + desiredCount);
            if (static_cast<int32_t>(currentValue) >= static_cast<int32_t>(desiredValue))
            {
                // Never reduce an existing vanilla skill level.
                continue;
            }
        }

        if (currentValue == desiredValue)
            continue;

        // FUN_140815480: *(int*)(skill + 0x10) = *(int*)(skill + 0x14).
        *reinterpret_cast<uint32_t*>(object + 0x14) = desiredValue;
        using ApplySkillValue_t = void(__fastcall*)(void*);
        const auto applySkillValue = reinterpret_cast<ApplySkillValue_t>(applyAddress);
        applySkillValue(reinterpret_cast<void*>(object));

        const uint32_t appliedValue = *reinterpret_cast<const uint32_t*>(object + 0x10);
        if (appliedValue != desiredValue)
        {
            char warning[256]{};
            std::snprintf(
                warning,
                sizeof(warning),
                "[AP SKILL] Apply did not reach target | Skill=%s | Expected=0x%08X | Actual=0x%08X",
                SKILL_DISPLAY_NAMES[skillIndex],
                desiredValue,
                appliedValue
            );
            LogMessage(SPF_LOG_WARN, warning);
            retryNeeded = true;
            continue;
        }

        changedAny = true;
        char logBuffer[256]{};
        if (skillIndex == 5)
        {
            std::snprintf(
                logBuffer,
                sizeof(logBuffer),
                "[AP SKILL] ADR options updated | Unlocked=%u/6 | Mask=0x%02X",
                desiredCount,
                appliedValue & 0x3Fu
            );
        }
        else
        {
            std::snprintf(
                logBuffer,
                sizeof(logBuffer),
                "[AP SKILL] Skill level updated | Skill=%s | Level=%u/6",
                SKILL_DISPLAY_NAMES[skillIndex],
                appliedValue
            );
        }
        LogMessage(SPF_LOG_INFO, logBuffer);
    }

    if (changedAny)
    {
        // FUN_1404AF020 refreshes the game's cached skill values from the two
        // global skill groups. It is called by ETS2 after the vanilla Apply UI.
        const uintptr_t refreshAddress = gameBase + REFRESH_SKILL_SNAPSHOT_RVA;
        static constexpr unsigned char REFRESH_PROLOGUE[] = { 0x48, 0x89, 0x5C, 0x24, 0x08 };

        if (IsExecutableAddress(refreshAddress) &&
            IsReadableRange(refreshAddress, sizeof(REFRESH_PROLOGUE)) &&
            std::memcmp(
                reinterpret_cast<const void*>(refreshAddress),
                REFRESH_PROLOGUE,
                sizeof(REFRESH_PROLOGUE)
            ) == 0)
        {
            using RefreshSkillSnapshot_t = void(__fastcall*)(void*);
            const auto refreshSkillSnapshot =
                reinterpret_cast<RefreshSkillSnapshot_t>(refreshAddress);
            refreshSkillSnapshot(reinterpret_cast<void*>(state));
            LogMessage(SPF_LOG_INFO, "[AP SKILL] ETS2 skill snapshot refreshed");
        }
        else
        {
            LogMessage(
                SPF_LOG_WARN,
                "[AP SKILL] Skill values were committed, but FUN_1404AF020 did not pass its address/prologue check"
            );
        }
    }

    if (retryNeeded)
        scheduleRetry();
}

// Le framework appelle ces callbacks lorsque le monde de jeu est chargé
// ou déchargé. Ils évitent de tenter cheat truck depuis les menus.
static void OnGameWorldReady()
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

static void OnWorldUnloaded()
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
static void OnUpdate()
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

// ============================================================
// PLUGIN MANIFEST
// ============================================================

static void UpdateConnectionStateWarnings(SPF_UI_API* ui)
{
    if (!ui || !ui->UI_ShowNotification || !ui->UI_HideNotification)
        return;

    const bool bridgeConnected =
        g_bridgeConnected.load(std::memory_order_acquire);
    const bool slotConnected =
        g_apSlotReady.load(std::memory_order_acquire);
    const bool fullyConnected = bridgeConnected && slotConnected;
    const bool serverWasDisconnected =
        g_apServerDisconnectedAfterConnection.load(std::memory_order_acquire);

    // Emit one short success notification only when the complete connection
    // transitions from unavailable to ready. It is intentionally not persistent.
    static bool wasFullyConnected = false;

    // State 1: the local Python bridge is unavailable.
    // State 2: the bridge is available, but no slot has connected yet.
    // State 3: a previously connected Archipelago server was disconnected.
    const bool shouldShowBridgeWarning = !bridgeConnected;
    const bool shouldShowSlotWarning =
        bridgeConnected && !slotConnected && !serverWasDisconnected;
    const bool shouldShowServerDisconnectedWarning =
        bridgeConnected && !slotConnected && serverWasDisconnected;

    // Hide warnings whose conditions have been resolved.
    if (!shouldShowBridgeWarning && g_bridgeDisconnectedWarningHandle)
    {
        ui->UI_HideNotification(g_bridgeDisconnectedWarningHandle);
        g_bridgeDisconnectedWarningHandle = nullptr;
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Hidden bridge-disconnected warning; local bridge is connected");
    }

    if (!shouldShowSlotWarning && g_slotDisconnectedWarningHandle)
    {
        ui->UI_HideNotification(g_slotDisconnectedWarningHandle);
        g_slotDisconnectedWarningHandle = nullptr;
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Hidden initial slot-waiting warning; Archipelago slot connected or state changed");
    }

    if (!shouldShowServerDisconnectedWarning && g_archipelagoServerDisconnectedWarningHandle)
    {
        ui->UI_HideNotification(g_archipelagoServerDisconnectedWarningHandle);
        g_archipelagoServerDisconnectedWarningHandle = nullptr;
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Hidden Archipelago server-disconnected warning; server connection restored or bridge offline");
    }

    // Show one permanent warning for each unresolved state. Duration 0.0f
    // means the notification remains until UI_HideNotification is called.
    if (shouldShowBridgeWarning && !g_bridgeDisconnectedWarningHandle)
    {
        static constexpr const char* MESSAGE =
            "Archipelago ETS2 client is not connected. Start the Euro Truck Simulator 2 Archipelago client.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        g_bridgeDisconnectedWarningHandle = ui->UI_ShowNotification(&params);
        if (g_bridgeDisconnectedWarningHandle)
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Showing persistent warning: Archipelago ETS2 client is not connected");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not create persistent bridge-disconnected warning");
        }
    }

    if (shouldShowSlotWarning && !g_slotDisconnectedWarningHandle)
    {
        static constexpr const char* MESSAGE =
            "SPF bridge is connected, but no Archipelago server is connected. Connect the Archipelago client to your archipelago server.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        g_slotDisconnectedWarningHandle = ui->UI_ShowNotification(&params);
        if (g_slotDisconnectedWarningHandle)
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Showing persistent warning: Archipelago slot is not connected");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not create persistent slot-disconnected warning");
        }
    }


    if (shouldShowServerDisconnectedWarning && !g_archipelagoServerDisconnectedWarningHandle)
    {
        static constexpr const char* MESSAGE =
            "Connection to the Archipelago server was lost. Reconnect the Archipelago client to your server.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        g_archipelagoServerDisconnectedWarningHandle = ui->UI_ShowNotification(&params);
        if (g_archipelagoServerDisconnectedWarningHandle)
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Showing persistent warning: Archipelago server connection was lost");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not create persistent Archipelago server-disconnected warning");
        }
    }

    if (fullyConnected && !wasFullyConnected)
    {
        static constexpr const char* MESSAGE =
            "Archipelago is fully connected. The SPF bridge and Archipelago server are ready.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_SUCCESS;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 5.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        const SPF_Notification_Handle handle = ui->UI_ShowNotification(&params);
        if (handle)
        {
            LogMessage(SPF_LOG_INFO,
                "[AP UI] Full Archipelago connection established; success notification shown");
        }
        else
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Could not create full-connection success notification");
        }
    }

    wasFullyConnected = fullyConnected;
}

static void DrawNotificationPump(
    SPF_UI_API* ui,
    void* /*userData*/
)
{
    static bool callbackLogged = false;
    static bool apiWarningLogged = false;

    if (!ui || !ui->UI_ShowNotification || !ui->UI_HideNotification)
    {
        if (!apiWarningLogged)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP UI] UI_ShowNotification or UI_HideNotification unavailable in draw callback"
            );

            apiWarningLogged = true;
        }

        return;
    }

    if (!callbackLogged)
    {
        callbackLogged = true;

        LogMessage(
            SPF_LOG_INFO,
            "[AP UI] Notification draw callback is running"
        );
    }

    apiWarningLogged = false;

    // Connection warnings are persistent and state-driven; reconcile them on
    // every UI frame, independently of the temporary notification queue.
    UpdateConnectionStateWarnings(ui);

    static auto nextNotificationAt =
        std::chrono::steady_clock::time_point{};

    const auto now = std::chrono::steady_clock::now();

    if (now < nextNotificationAt)
        return;

    PendingUiNotification notification;
    size_t remainingAfterDequeue = 0;

    {
        std::lock_guard<std::mutex> lock(g_uiNotificationMutex);

        if (g_pendingUiNotifications.empty())
            return;

        notification = std::move(g_pendingUiNotifications.front());
        g_pendingUiNotifications.pop_front();
        remainingAfterDequeue = g_pendingUiNotifications.size();
    }

    char dispatchBuffer[256]{};
    std::snprintf(
        dispatchBuffer,
        sizeof(dispatchBuffer),
        "[AP UI DEBUG] Dispatching notification | Type=%d | Length=%llu | Remaining=%llu",
        static_cast<int>(notification.type),
        static_cast<unsigned long long>(notification.message.size()),
        static_cast<unsigned long long>(remainingAfterDequeue)
    );
    LogMessage(SPF_LOG_INFO, dispatchBuffer);

    SPF_Notification_Params params{};

    params.type = notification.type;
    params.message = notification.message.c_str();
    params.mode = SPF_NOTIF_MODE_STACK;
    params.duration = 5.0f;

    params.r = 0.0f;
    params.g = 0.0f;
    params.b = 0.0f;
    params.a = 0.0f;

    params.custom_icon = nullptr;

    const SPF_Notification_Handle handle =
        ui->UI_ShowNotification(&params);

    if (!handle)
    {
        // SPF n'a pas créé la notification :
        // la remettre en tête de file pour ne pas la perdre.
        size_t pendingCount = 0;

        {
            std::lock_guard<std::mutex> lock(g_uiNotificationMutex);

            g_pendingUiNotifications.push_front(
                std::move(notification)
            );

            pendingCount = g_pendingUiNotifications.size();
        }

        nextNotificationAt =
            now + std::chrono::milliseconds(1500);

        char buffer[192]{};

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP UI] SPF notification failed | Pending=%llu | Retry scheduled",
            static_cast<unsigned long long>(pendingCount)
        );

        LogMessage(SPF_LOG_WARN, buffer);

        return;
    }

    char successBuffer[192]{};
    std::snprintf(
        successBuffer,
        sizeof(successBuffer),
        "[AP UI] SPF notification created successfully | Type=%d | Length=%llu",
        static_cast<int>(notification.type),
        static_cast<unsigned long long>(notification.message.size())
    );
    LogMessage(SPF_LOG_INFO, successBuffer);

    // Espacer les notifications pour éviter de saturer l'écran.
    nextNotificationAt =
        now + std::chrono::milliseconds(650);
}


static void OnRegisterUI(SPF_UI_API* ui)
{
    LogMessage(SPF_LOG_INFO, "[AP UI DEBUG] OnRegisterUI invoked");

    if (!ui || !ui->UI_RegisterDrawCallbackWithFlags)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP UI] SPF UI API or draw callback registration unavailable"
        );
        return;
    }

    const SPF_WindowFlags flags = static_cast<SPF_WindowFlags>(
        SPF_WINDOW_FLAG_NO_TITLE_BAR |
        SPF_WINDOW_FLAG_NO_RESIZE |
        SPF_WINDOW_FLAG_NO_MOVE |
        SPF_WINDOW_FLAG_NO_SCROLLBAR |
        SPF_WINDOW_FLAG_NO_COLLAPSE |
        SPF_WINDOW_FLAG_NO_BACKGROUND |
        SPF_WINDOW_FLAG_NO_SAVED_SETTINGS |
        SPF_WINDOW_FLAG_NO_MOUSE_INPUTS
        );

    ui->UI_RegisterDrawCallbackWithFlags(
        PLUGIN_NAME,
        UI_NOTIFICATION_WINDOW_ID,
        DrawNotificationPump,
        nullptr,
        flags
    );

    LogMessage(SPF_LOG_INFO, "[AP UI DEBUG] Draw callback registration requested");

    // S'assurer que la fenêtre de traitement reste visible.
    if (ui->UI_GetWindowHandle && ui->UI_SetVisibility)
    {
        SPF_Window_Handle* window = ui->UI_GetWindowHandle(
            PLUGIN_NAME,
            UI_NOTIFICATION_WINDOW_ID
        );

        if (window)
        {
            ui->UI_SetVisibility(window, true);

            LogMessage(
                SPF_LOG_INFO,
                "[AP UI] Notification pump window forced visible"
            );
        }
        else
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP UI] Could not retrieve notification pump window"
            );
        }
    }

    LogMessage(
        SPF_LOG_INFO,
        "[AP UI] Archipelago item notification overlay registered"
    );
}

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

static void OnLoad(const SPF_Load_API* loadAPI)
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

static void OnActivated(const SPF_Core_API* coreAPI)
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

// ============================================================
// PLUGIN UNLOAD
// ============================================================

static void OnUnload()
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

// ============================================================
// SPF EXPORTS
// ============================================================

extern "C"
{
    SPF_PLUGIN_EXPORT bool SPF_GetManifestAPI(SPF_Manifest_API* out_api)
    {
        if (!out_api)
            return false;

        out_api->BuildManifest = BuildManifest;
        return true;
    }

    SPF_PLUGIN_EXPORT bool SPF_GetPlugin(SPF_Plugin_Exports* exports)
    {
        if (!exports)
            return false;

        exports->OnLoad = OnLoad;
        exports->OnActivated = OnActivated;
        exports->OnUnload = OnUnload;

        exports->OnUpdate = OnUpdate;

        exports->OnRegisterUI = OnRegisterUI;
        exports->OnSettingChanged = nullptr;
        exports->OnGameWorldReady = OnGameWorldReady;
        exports->OnLanguageChanged = nullptr;
        exports->OnWorldUnloaded = OnWorldUnloaded;

        return true;
    }
}
