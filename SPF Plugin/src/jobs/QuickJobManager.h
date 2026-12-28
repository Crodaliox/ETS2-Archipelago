#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>

// Limite de Quick Jobs et consommation des accès temporaires.
extern std::atomic<int64_t> g_quickJobsDisplayLimit;
extern std::atomic<bool> g_acceptQuickJobLogEvents;
extern std::mutex g_quickJobEventMutex;
extern std::deque<std::chrono::steady_clock::time_point> g_pendingQuickJobSelections;
extern std::deque<std::chrono::steady_clock::time_point> g_pendingMissionStarts;

void SetQuickJobsDisplayLimit(int64_t newLimit);
void OnQuickJobGameLogLine(const char* message, void* userData);
void ProcessPendingQuickJobConsumptions();
void HandleJobStateChange(bool currentOnJob, const char* source);
