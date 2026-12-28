#pragma once

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <mutex>
#include <string>

// Shared state for plugin configuration, persisted across sessions. Access must be synchronized with g_configMutex.
inline constexpr int64_t MAX_QUICK_JOBS = 1024;

inline constexpr const char* AP_BRIDGE_HOST = "127.0.0.1";
inline constexpr unsigned short AP_BRIDGE_PORT = 39821;
inline constexpr int AP_BRIDGE_PROTOCOL = 1;

inline constexpr double MIN_CITY_DISCOVERY_RADIUS_METERS = 100.0;
inline constexpr double MAX_CITY_DISCOVERY_RADIUS_METERS = 5000.0;

inline constexpr uint64_t DEFAULT_DELIVERY_LOCATION_COUNT = 2;
inline constexpr uint64_t MAX_DELIVERY_LOCATIONS = 1000;
inline constexpr uint64_t DEFAULT_LEVEL_LOCATION_COUNT = 36;
inline constexpr uint64_t MAX_LEVEL_LOCATIONS = 150;
inline constexpr uint64_t DEFAULT_DELIVERY_CITIES_GOAL = 15;
inline constexpr uint64_t MAX_DELIVERY_CITIES_GOAL = 1000;
inline constexpr const char* DELIVERY_CITY_GOAL_EVENT_ID = "ets2-delivery-cities-goal";

inline constexpr uint32_t MAX_SKILL_UPGRADES_PER_CATEGORY = 6;

extern std::atomic<double> g_cityDiscoveryRadiusMeters;
extern std::atomic<bool> g_cityDiscoveryRadiusReceived;
extern std::atomic<uint64_t> g_deliveryLocationCount;
extern std::atomic<bool> g_deliveryLocationCountReceived;
extern std::atomic<uint64_t> g_levelLocationCount;
extern std::atomic<bool> g_levelLocationCountReceived;
extern std::atomic<uint64_t> g_deliveryCitiesGoal;
extern std::atomic<uint64_t> g_deliveryCityCountingMode;
extern std::atomic<bool> g_deliveryCitiesGoalReceived;
extern std::atomic<bool> g_deliveryCityCountingReceived;

extern std::mutex g_apPlayerNameMutex;
extern std::string g_apPlayerName;

void ApplyCityDiscoveryRadiusFromMessage(const std::string& message);
void ApplyDeliveryLocationCountFromMessage(const std::string& message);
void ApplyLevelLocationCountFromMessage(const std::string& message);
void ApplyDeliveryCitiesGoalFromMessage(const std::string& message);
void ApplyDeliveryCitiesGoalCitiesFromMessage(const std::string& message);
void ApplyDeliveryCityCountingFromMessage(const std::string& message);
void ApplyPlayerNameFromMessage(const std::string& message);
