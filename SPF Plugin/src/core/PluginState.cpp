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
// Tells "waiting for a slot" apart from a lost server connection.
std::atomic<bool> g_apSlotEverConnected{ false };
std::atomic<bool> g_apServerDisconnectedAfterConnection{ false };

// Cities already discovered in this AP session.
// Guarded by g_progressMutex and saved in the session file.
std::set<std::string> g_discoveredCities;

// Cities with at least one completed delivery, saved per session.
// Separate from proximity discovery.
std::set<std::string> g_deliveryCities;
// Cities required by the goal, from slot data. Guarded by g_progressMutex.
std::set<std::string> g_requiredDeliveryCities;
std::atomic<bool> g_deliveryCityGoalCitiesReceived{ false };

// Restored from the session file.
int64_t g_permanentQuickJobs = 0;
int64_t g_temporaryQuickJobsAvailable = 0;

// Trucks received but not yet delivered.
// Guarded by g_progressMutex and saved with the session.
std::deque<std::string> g_pendingTruckRewards;

// "cheat truck" needs a loaded world and no active job.
std::atomic<bool> g_gameWorldReady{ false };

// Last seen SPF_JobData::on_job.
bool g_jobStateInitialized = false;
bool g_previousOnJob = false;

// Guards the counters, the session and the item index.
std::mutex g_progressMutex;

// Active SPF persistence identity. The Python client keeps the AP room identity
// separately and sends a run-specific session ID for every local ETS2 run.
std::string g_activeSessionId;
uint64_t g_nextItemIndex = 0;

// Completed deliveries in this local run.
uint64_t g_deliveryCheckCounter = 0;

std::atomic<bool> g_deliveryCityGoalCompletionPending{ false };

// Highest level already queued as a check. Guarded by g_progressMutex.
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
// Vanilla skill values captured before the first AP upgrade, so upgrades
// add to existing skills and never lower them.
uint32_t g_skillBaseValues[6]{};
bool g_skillBaseValuesInitialized = false;
std::atomic<bool> g_skillRefreshRequested{ false };

// State is kept outside the game and Archipelago folders, one file per local run.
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

// The client keeps the original 24-character AP session hash at the start of
// every SPF ID. Additional local runs are encoded as:
//     <ap-session-hash>_run_<run-hash>
// This lets us recognize two local run files belonging to the same AP room.
static std::string GetArchipelagoRoomIdentity(const std::string& sessionId)
{
    static constexpr const char* RUN_SEPARATOR = "_run_";
    const size_t separator = sessionId.find(RUN_SEPARATOR);
    if (separator == std::string::npos)
        return sessionId;
    return sessionId.substr(0, separator);
}

static bool BelongsToSameArchipelagoRoom(
    const std::string& firstSessionId,
    const std::string& secondSessionId
)
{
    if (firstSessionId.empty() || secondSessionId.empty())
        return false;

    return GetArchipelagoRoomIdentity(firstSessionId) ==
        GetArchipelagoRoomIdentity(secondSessionId);
}

// Merge pending checks without duplicating an event ID. Pending checks are
// room-wide, unlike skills, deliveries, truck rewards and other run progress.
static void MergePendingLocationChecks(
    std::deque<PendingLocationCheck>& destination,
    const std::deque<PendingLocationCheck>& source
)
{
    for (const auto& sourceCheck : source)
    {
        const auto alreadyQueued = std::find_if(
            destination.begin(),
            destination.end(),
            [&sourceCheck](const PendingLocationCheck& check)
            {
                return check.eventId == sourceCheck.eventId;
            }
        );

        if (alreadyQueued == destination.end())
            destination.push_back(sourceCheck);
    }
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

        // MoveFileEx can overwrite the existing file.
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

// Caller must hold g_progressMutex. This also locks g_locationCheckMutex, so
// never take g_progressMutex while holding g_locationCheckMutex.
bool SavePluginStateLocked()
{
    // No slot yet: keep everything in memory until welcome.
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

    // Saved so city checks are not sent again after a restart of this run.
    for (const auto& cityName : g_discoveredCities)
        output << "discovered_city=" << cityName << "\n";

    for (const auto& cityName : g_deliveryCities)
        output << "delivery_city=" << cityName << "\n";

    for (const auto& truckId : g_pendingTruckRewards)
        output << "pending_truck=" << truckId << "\n";

    {
        std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);

        for (const auto& check : g_pendingLocationChecks)
        {
            // "|" is the separator, so event IDs and location names must not contain it.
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
    bool sameArchipelagoRoom = false;
    std::string previousSessionId;
    uint64_t runtimeDeliveryCounter = 0;
    uint64_t runtimeHighestLevelCheckQueued = 0;
    std::set<std::string> runtimeDiscoveredCities;
    std::set<std::string> runtimeDeliveryCities;
    std::deque<PendingLocationCheck> runtimePendingChecks;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        if (g_activeSessionId == sessionId)
            return true;

        hadPreviousSession = !g_activeSessionId.empty();
        previousSessionId = g_activeSessionId;

        // Persist the currently active run before replacing the in-memory state.
        // Item and location paths normally save immediately, but this also
        // protects state when switching runs while an update is in progress.
        if (hadPreviousSession && !SavePluginStateLocked())
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP STATE] Could not save the active run before switching state"
            );
            return false;
        }

        sameArchipelagoRoom = BelongsToSameArchipelagoRoom(
            previousSessionId,
            sessionId
        );

        runtimeDeliveryCounter = g_deliveryCheckCounter;
        runtimeHighestLevelCheckQueued = g_highestLevelCheckQueued;
        runtimeDiscoveredCities = g_discoveredCities;
        runtimeDeliveryCities = g_deliveryCities;

        // Lock order is progress then location everywhere in this module.
        // Snapshot old pending checks so they can be transferred to another
        // run of the same AP room without carrying any other local progress.
        {
            std::lock_guard<std::mutex> locationLock(g_locationCheckMutex);
            runtimePendingChecks = g_pendingLocationChecks;
        }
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
        char buffer[704]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP STATE] Switching run state | previous=%s | requested=%s | previousSessionLoaded=%s | sameArchipelagoRoom=%s | stateFileExists=%s",
            previousSessionId.empty() ? "none" : previousSessionId.c_str(),
            sessionId.c_str(),
            hadPreviousSession ? "yes" : "no",
            sameArchipelagoRoom ? "yes" : "no",
            stateFileExists ? "yes" : "no"
        );
        LogMessage(SPF_LOG_INFO, buffer);
    }

    // Checks may have been queued before the first session was known.
    // Preserve the original behavior for the first-ever session load.
    if (!stateFileExists && !hadPreviousSession)
    {
        deliveryCounter = runtimeDeliveryCounter;
        highestLevelCheckQueued = runtimeHighestLevelCheckQueued;
        discoveredCities = runtimeDiscoveredCities;
        deliveryCities = runtimeDeliveryCities;
        pendingChecks = runtimePendingChecks;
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
                    // Ignore unknown cities.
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
                    // Only load known truck IDs.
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
                // Skip the malformed value and keep reading.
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
        // Same lock order as QueueCityDiscoveryLocationCheck (progress, then location),
        // so no city event is lost while the run-specific state is restored.
        std::lock_guard<std::mutex> progressLock(g_progressMutex);

        if (!stateFileExists && !hadPreviousSession)
        {
            // Keep progress made while the first session was loading.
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

        // Pending checks are the only C++ progress that must cross from one
        // local run file to another inside the same Archipelago room.
        if (sameArchipelagoRoom)
            MergePendingLocationChecks(pendingChecks, runtimePendingChecks);

        // Also include any checks queued while the file was being read.
        if (!stateFileExists && !hadPreviousSession)
        {
            MergePendingLocationChecks(pendingChecks, g_pendingLocationChecks);
        }
        else if (sameArchipelagoRoom)
        {
            MergePendingLocationChecks(pendingChecks, g_pendingLocationChecks);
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

    // Persist the newly selected run immediately. This updates last_session.txt
    // even when the new run has not received an item or completed a delivery yet.
    if (!SavePluginState())
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP STATE] Failed to persist the newly restored run state"
        );
        return false;
    }

    char buffer[704];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP STATE] Run state restored | session=%s | previous=%s | file=%s | sameArchipelagoRoom=%s | nextItemIndex=%llu | permanent=%lld | temporary=%lld | deliveryCounter=%llu | highestLevelCheck=%llu | pendingChecks=%llu",
        sessionId.c_str(),
        previousSessionId.empty() ? "none" : previousSessionId.c_str(),
        stateFileExists ? "existing" : "new",
        sameArchipelagoRoom ? "yes" : "no",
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
