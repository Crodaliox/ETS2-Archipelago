#include "utils/Config.h"

#include "archipelago/CheckManager.h"
#include "core/PluginState.h"
#include "jobs/DeliveryManager.h"
#include "utils/Json.h"
#include "utils/Logger.h"
#include "world/CityDatabase.h"
#include <cstdio>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

std::atomic<double> g_cityDiscoveryRadiusMeters{ 1000.0 };
std::atomic<bool> g_cityDiscoveryRadiusReceived{ false };

std::atomic<uint64_t> g_deliveryLocationCount{
    DEFAULT_DELIVERY_LOCATION_COUNT
};

std::atomic<bool> g_deliveryLocationCountReceived{ false };

std::atomic<uint64_t> g_levelLocationCount{
    DEFAULT_LEVEL_LOCATION_COUNT
};

std::atomic<bool> g_levelLocationCountReceived{ false };

std::atomic<uint64_t> g_deliveryCitiesGoal{ DEFAULT_DELIVERY_CITIES_GOAL };
std::atomic<uint64_t> g_deliveryCityCountingMode{ 0 };
std::atomic<bool> g_deliveryCitiesGoalReceived{ false };
std::atomic<bool> g_deliveryCityCountingReceived{ false };

std::mutex g_apPlayerNameMutex;
std::string g_apPlayerName = "Archipelago";

void ApplyCityDiscoveryRadiusFromMessage(const std::string& message)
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

void ApplyDeliveryLocationCountFromMessage(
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

void ApplyLevelLocationCountFromMessage(const std::string& message)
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

void ApplyDeliveryCitiesGoalFromMessage(const std::string& message)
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

void ApplyDeliveryCitiesGoalCitiesFromMessage(const std::string& message)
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

void ApplyDeliveryCityCountingFromMessage(const std::string& message)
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

void ApplyPlayerNameFromMessage(const std::string& message)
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
