#include "core/PluginState.h"

#include "archipelago/CheckManager.h"
#include "archipelago/ItemManager.h"
#include "jobs/DeliveryManager.h"
#include "jobs/QuickJobManager.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "world/CityDatabase.h"
#include "core/Platform.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>

const SPF_Core_API* g_coreAPI = nullptr;

std::atomic<bool> g_apSlotReady{ false };
// Distinguish the initial "waiting for a slot" state from a real server
// disconnection after a successful Archipelago slot connection.
std::atomic<bool> g_apSlotEverConnected{ false };
std::atomic<bool> g_apServerDisconnectedAfterConnection{ false };

// Villes déjà attribuées pour la session Archipelago courante.
// Protégé par g_progressMutex et sauvegardé dans le fichier de session.
std::set<std::string> g_discoveredCities;

// Cities in which the player has completed at least one delivery.
// This is separate from proximity-based city discovery and is persisted per AP session.
std::set<std::string> g_deliveryCities;
// Exact per-seed set of cities required by the final objective.
// Protected by g_progressMutex and supplied by Archipelago slot data.
std::set<std::string> g_requiredDeliveryCities;
std::atomic<bool> g_deliveryCityGoalCitiesReceived{ false };

// Items Archipelago actuellement appliqués.
// Ces valeurs sont restaurées depuis le fichier de progression du slot.
int64_t g_permanentQuickJobs = 0;
int64_t g_temporaryQuickJobsAvailable = 0;

// Récompenses camion reçues d'Archipelago mais pas encore exécutées.
// Cette file est protégée par g_progressMutex et persistée avec la session.
std::deque<std::string> g_pendingTruckRewards;

// Le monde doit être chargé et aucune mission ne doit être active
// avant d'envoyer une commande "cheat truck".
std::atomic<bool> g_gameWorldReady{ false };

// Etat précédent de SPF_JobData::on_job.
bool g_jobStateInitialized = false;
bool g_previousOnJob = false;

// Synchronise les accès aux compteurs, à la session et à l'index ReceivedItems.
std::mutex g_progressMutex;

// Identité de la session AP active et prochain index attendu.
std::string g_activeSessionId;
uint64_t g_nextItemIndex = 0;

// Compteur de livraisons terminées pour la session Archipelago.
uint64_t g_deliveryCheckCounter = 0;

std::atomic<bool> g_deliveryCityGoalCompletionPending{ false };

// Highest level for which a Location check has been queued in this AP session.
// Protected by g_progressMutex and persisted in the session state file.
uint64_t g_highestLevelCheckQueued = 0;

static constexpr const char* SKILL_STATE_KEYS[] = {
    "skill_upgrade_long_distance",
    "skill_upgrade_high_value",
    "skill_upgrade_fragile",
    "skill_upgrade_just_in_time",
    "skill_upgrade_eco_driving",
    "skill_upgrade_adr"
};
uint32_t g_skillUpgradeCounts[6]{};
// Snapshot of the profile's vanilla skill values captured before the first AP
// upgrade. Keeping it per session makes AP upgrades additive without ever
// reducing skills that were already present in the profile.
uint32_t g_skillBaseValues[6]{};
bool g_skillBaseValuesInitialized = false;
std::atomic<bool> g_skillRefreshRequested{ false };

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

bool IsSafeSessionId(const std::string& sessionId)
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
bool SavePluginStateLocked()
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

bool SavePluginState()
{
    std::lock_guard<std::mutex> progressLock(g_progressMutex);
    return SavePluginStateLocked();
}

bool LoadPluginStateForSession(const std::string& sessionId)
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

void LoadLastPluginSession()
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
