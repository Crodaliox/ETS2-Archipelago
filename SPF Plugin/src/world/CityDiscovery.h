#pragma once

#include <SPF_GameWorld_API.h>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

// discovered cities and their proximity information, persisted across sessions. Access must be synchronized with g_progressMutex.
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

extern SPF_GameWorld_API* g_gameWorldAPI;
extern std::vector<CityProximityInfo> g_cities;
extern bool g_cityCacheReady;
extern std::chrono::steady_clock::time_point g_lastCityCacheAttempt;

bool RefreshCityCache();
void ProcessCityProximity();
