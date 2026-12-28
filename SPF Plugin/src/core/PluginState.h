#pragma once

#include <SPF_Plugin.h>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <string>

// Shared state for the plugin, persisted across sessions. Access must be synchronized with g_progressMutex.
extern const SPF_Core_API* g_coreAPI;

// Protégés par g_progressMutex.
extern std::mutex g_progressMutex;
extern std::string g_activeSessionId;
extern uint64_t g_nextItemIndex;
extern int64_t g_permanentQuickJobs;
extern int64_t g_temporaryQuickJobsAvailable;
extern uint64_t g_deliveryCheckCounter;
extern uint64_t g_highestLevelCheckQueued;
extern std::deque<std::string> g_pendingTruckRewards;
extern std::set<std::string> g_discoveredCities;
extern std::set<std::string> g_deliveryCities;
extern std::set<std::string> g_requiredDeliveryCities;
extern uint32_t g_skillUpgradeCounts[6];
extern uint32_t g_skillBaseValues[6];
extern bool g_skillBaseValuesInitialized;
extern bool g_jobStateInitialized;
extern bool g_previousOnJob;

extern std::atomic<bool> g_apSlotReady;
extern std::atomic<bool> g_apSlotEverConnected;
extern std::atomic<bool> g_apServerDisconnectedAfterConnection;
extern std::atomic<bool> g_gameWorldReady;
extern std::atomic<bool> g_skillRefreshRequested;
extern std::atomic<bool> g_deliveryCityGoalCitiesReceived;
extern std::atomic<bool> g_deliveryCityGoalCompletionPending;

// SavePluginStateLocked : call with g_progressMutex already locked.
// Locking order : g_progressMutex then g_locationCheckMutex.
bool SavePluginStateLocked();
bool SavePluginState();
bool IsSafeSessionId(const std::string& sessionId);
bool LoadPluginStateForSession(const std::string& sessionId);
void LoadLastPluginSession();
