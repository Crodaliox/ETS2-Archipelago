#include "archipelago/ItemManager.h"

#include "archipelago/ArchipelagoManager.h"
#include "core/PluginState.h"
#include "jobs/DeliveryManager.h"
#include "jobs/QuickJobManager.h"
#include "ui/NotificationManager.h"
#include "utils/Config.h"
#include "utils/Json.h"
#include "utils/Logger.h"
#include "world/CityDatabase.h"
#include <SPF_GameConsole_API.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

// The Python client sends item_kind = "truck_<truck_id>".
// truck_id is the argument of the "cheat truck <truck_id>" console command.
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

bool IsKnownTruckId(const std::string& truckId)
{
    for (const auto& mapping : TRUCK_ITEM_MAPPINGS)
    {
        if (truckId == mapping.truckId)
            return true;
    }

    return false;
}

// Same order as the skill screen. Returns -1 if the item is not a skill.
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

static bool SendItemAcknowledgement(
    SOCKET socketHandle,
    const std::string& sessionId,
    uint64_t itemIndex,
    bool applied
)
{
    char ackMessage[512]{};
    std::snprintf(
        ackMessage,
        sizeof(ackMessage),
        "{\"type\":\"item_ack\",\"session_id\":\"%s\",\"index\":%llu,\"applied\":%s}\n",
        sessionId.c_str(),
        static_cast<unsigned long long>(itemIndex),
        applied ? "true" : "false"
    );

    return BridgeSendAll(
        socketHandle,
        ackMessage,
        static_cast<int>(std::strlen(ackMessage))
    );
}

// Items are identified by (session_id, index), not by Location ID.
// The Python client only advances its cursor after receiving item_ack.
bool HandleReceivedItem(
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
    bool notifyItem = true; // Backward-compatible default for older Python clients.
    GetJsonBoolField(message, "notify", notifyItem);

    if (!GetJsonUInt64Field(message, "protocol", protocolVersion) ||
        protocolVersion != AP_BRIDGE_PROTOCOL ||
        !IsSafeSessionId(sessionId) ||
        !GetJsonUInt64Field(message, "index", itemIndex))
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP ITEM] Invalid received_item message (missing session_id or index)"
        );
        return true; // No ACK, but keep the connection open.
    }

    char receivedBuffer[800]{};
    std::snprintf(
        receivedBuffer,
        sizeof(receivedBuffer),
        "[AP ITEM] Received from Python | session=%s | index=%llu | item_name=%s | item_kind=%s | notify=%s | source_player=%s | source_location=%s",
        sessionId.c_str(),
        static_cast<unsigned long long>(itemIndex),
        itemName.empty() ? "<empty>" : itemName.c_str(),
        itemKind.empty() ? "<empty>" : itemKind.c_str(),
        notifyItem ? "yes" : "no",
        sourcePlayerName.empty() ? "<unknown>" : sourcePlayerName.c_str(),
        sourceLocationName.empty() ? "<unknown>" : sourceLocationName.c_str()
    );
    LogMessage(SPF_LOG_INFO, receivedBuffer);

    // The active run is selected only by the welcome/settings handshake.
    // Never let an item packet switch the plugin back to an old save's state.
    bool incomingSessionIsActive = false;
    std::string activeSessionId;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        activeSessionId = g_activeSessionId;
        incomingSessionIsActive = (g_activeSessionId == sessionId);
    }

    if (!incomingSessionIsActive)
    {
        char buffer[640]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP ITEM] Rejected item for inactive run | incoming=%s | active=%s | index=%llu",
            sessionId.c_str(),
            activeSessionId.empty() ? "<none>" : activeSessionId.c_str(),
            static_cast<unsigned long long>(itemIndex)
        );
        LogMessage(SPF_LOG_WARN, buffer);

        // applied=false tells the Python bridge to stop retrying once it
        // observes that the context has moved to another run.
        return SendItemAcknowledgement(
            socketHandle,
            sessionId,
            itemIndex,
            false
        );
    }

    bool duplicate = false;
    bool outOfOrder = false;
    bool unsupported = false;
    bool suppressNotification = false;
    bool sessionChanged = false;

    int64_t newLimit = 0;
    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;
    size_t pendingTruckCount = 0;
    int receivedSkillIndex = -1;
    uint32_t receivedSkillCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // Recheck under the same lock used to mutate the local run state.
        if (g_activeSessionId != sessionId)
        {
            sessionChanged = true;
        }
        else
        {
            expectedIndex = g_nextItemIndex;

            if (itemIndex < g_nextItemIndex)
            {
                // Already saved; the ACK was probably lost.
                duplicate = true;
            }
            else if (itemIndex > g_nextItemIndex)
            {
                // Gap in the indexes: no ACK, so Python resends or resyncs.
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
                        unsupported = true; // Already at the cap.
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
                    // Only queue the truck here. ProcessPendingTruckRewards() delivers it
                    // once the world is loaded and no job is active.
                    g_pendingTruckRewards.emplace_back(truckId);
                }
                else if (itemKind == "delivery_city_completed" ||
                    itemName == "Delivery City Completed")
                {
                    // Internal progression token placed on every Delivery City location.
                    // Its source location ID lets us rebuild progress on a new PC or profile.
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
                    // The saved counter is the target rank. OnUpdate applies it, which is safe
                    // to repeat if the game crashed before the state was saved.
                    if (g_skillUpgradeCounts[receivedSkillIndex] < MAX_SKILL_UPGRADES_PER_CATEGORY)
                        ++g_skillUpgradeCounts[receivedSkillIndex];
                    else
                        unsupported = true; // Already has all six upgrades.

                    receivedSkillCount = g_skillUpgradeCounts[receivedSkillIndex];
                }
                else
                {
                    // Unknown kinds are still acknowledged so they do not block later items.
                    unsupported = true;
                }

                ++g_nextItemIndex;

                // Save before sending the ACK.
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
    }

    if (sessionChanged)
    {
        LogMessage(SPF_LOG_WARN,
            "[AP ITEM] Run changed while received item was being processed; item rejected");
        return SendItemAcknowledgement(
            socketHandle,
            sessionId,
            itemIndex,
            false
        );
    }

    if (!duplicate && receivedSkillIndex >= 0 && !unsupported)
        g_skillRefreshRequested.store(true, std::memory_order_release);

    if (outOfOrder)
    {
        char buffer[256]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP ITEM] Received index out of order | received=%llu | expected=%llu",
            static_cast<unsigned long long>(itemIndex),
            static_cast<unsigned long long>(expectedIndex)
        );
        LogMessage(SPF_LOG_ERROR, buffer);
        return true; // No ACK: Python retries or resyncs.
    }

    if (!duplicate)
        SetQuickJobsDisplayLimit(newLimit);

    // Historical replay items are still applied and persisted, but do not
    // reproduce the notification history from another save/run.
    if (!duplicate && !suppressNotification && notifyItem)
    {
        const std::string displayItemName =
            !itemName.empty() ? itemName :
            (!itemKind.empty() ? itemKind : "Archipelago item");

        QueueReceivedItemNotification(
            displayItemName,
            sourcePlayerName,
            sourceLocationName,
            sessionId
        );
    }

    if (!SendItemAcknowledgement(socketHandle, sessionId, itemIndex, true))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP ITEM] Failed to send item_ack; Python will retry"
        );
        return false;
    }

    char logBuffer[800]{};
    std::snprintf(
        logBuffer,
        sizeof(logBuffer),
        "[AP ITEM] %s | Session=%s | Index=%llu | Name=%s | Kind=%s | Notify=%s | Source=%s / %s | Permanent=%lld | TemporaryAvailable=%lld | PendingTrucks=%llu | DisplayLimit=%lld",
        duplicate ? "Duplicate already applied; ACK resent" :
        (unsupported ? "Item ignored and acknowledged" : "Item applied/queued and acknowledged"),
        sessionId.c_str(),
        static_cast<unsigned long long>(itemIndex),
        itemName.empty() ? "unknown" : itemName.c_str(),
        itemKind.empty() ? "unknown" : itemKind.c_str(),
        notifyItem ? "yes" : "no",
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

    return true;
}

// Runs from OnUpdate(). The TCP thread must never call the GameConsole API.
void ProcessPendingTruckRewards()
{
    static auto nextAttempt = (std::chrono::steady_clock::time_point::min)();
    static bool cheatEnableRequested = false;
    static bool apiWarningLogged = false;
    // Set once "cheat truck" is accepted. The reward stays queued until the
    // save command is accepted too.
    static std::string truckCommandDispatchedFor;

    const auto now = std::chrono::steady_clock::now();

    if (!g_gameWorldReady.load())
        return;

    if (now < nextAttempt)
        return;

    std::string truckId;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // Wait for the first job state, and never run commands during a job.
        if (!g_jobStateInitialized || g_previousOnJob || g_pendingTruckRewards.empty())
        {
            if (g_pendingTruckRewards.empty())
                truckCommandDispatchedFor.clear();
            return;
        }

        truckId = g_pendingTruckRewards.front();
    }

    // The head of the queue can change after a session switch.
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

    // Step 1: give the truck. Only this command needs developer cheats.
    if (truckCommandDispatchedFor != truckId)
    {
        // "cheat truck" requires g_developer > 0.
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
            char logBuffer[768]{};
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

        // Keep the reward queued until the game is saved.
        truckCommandDispatchedFor = truckId;
        nextAttempt = now + std::chrono::seconds(2);

        char logBuffer[384]{};
        std::snprintf(
            logBuffer,
            sizeof(logBuffer),
            "[AP TRUCK] Truck command accepted; profile save scheduled | Truck=%s",
            truckId.c_str()
        );
        LogMessage(SPF_LOG_INFO, logBuffer);
        return;
    }

    // Step 2: save the profile, after giving the command time to run.
    char saveErrorBuffer[512]{};
    const int saveAccepted = console->GCon_ExecuteCommandEx(
        "save",
        saveErrorBuffer,
        static_cast<int>(sizeof(saveErrorBuffer))
    );

    if (!saveAccepted)
    {
        char logBuffer[768]{};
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

    // If the plugin state cannot be saved, requeue the reward and retry
    // so it is never lost.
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
        char logBuffer[448]{};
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
    // One reward at a time.
    nextAttempt = now + std::chrono::milliseconds(750);
}
