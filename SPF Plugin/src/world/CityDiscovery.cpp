#include "world/CityDiscovery.h"

#include "archipelago/CheckManager.h"
#include "core/PluginState.h"
#include "telemetry/TruckEvents.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include "world/CityDatabase.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

SPF_GameWorld_API* g_gameWorldAPI = nullptr;

std::vector<CityProximityInfo> g_cities;
bool g_cityCacheReady = false;
std::chrono::steady_clock::time_point g_lastCityCacheAttempt{};
static std::chrono::steady_clock::time_point g_lastCityRangeLog{};

static void QueueCityDiscoveryLocationCheck(const std::string& cityName);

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

bool RefreshCityCache()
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

void ProcessCityProximity()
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
