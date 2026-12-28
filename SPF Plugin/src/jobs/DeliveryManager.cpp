#include "jobs/DeliveryManager.h"

#include "archipelago/CheckManager.h"
#include "core/PluginState.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "world/CityDatabase.h"
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>

// ============================================================
// QUEUE DELIVERY LOCATION CHECK
// ============================================================


void QueueDeliveryLocationCheck()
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

void QueueDeliveryCityLocationChecks(const SPF_JobConstants& jobConstants)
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

size_t CountCompletedRequiredDeliveryCitiesLocked()
{
    size_t completed = 0;
    for (const auto& requiredCity : g_requiredDeliveryCities)
    {
        if (g_deliveryCities.find(requiredCity) != g_deliveryCities.end())
            ++completed;
    }
    return completed;
}
