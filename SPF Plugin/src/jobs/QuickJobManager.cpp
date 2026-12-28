#include "jobs/QuickJobManager.h"

#include "core/PluginState.h"
#include "telemetry/TelemetryManager.h"
#include "utils/Config.h"
#include "utils/Logger.h"
#include <cstdio>
#include <cstring>

std::atomic<bool> g_acceptQuickJobLogEvents{ false };

std::mutex g_quickJobEventMutex;
std::deque<std::chrono::steady_clock::time_point> g_pendingQuickJobSelections;
std::deque<std::chrono::steady_clock::time_point> g_pendingMissionStarts;
static constexpr auto QUICK_JOB_EVENT_MATCH_WINDOW = std::chrono::seconds(5);
static constexpr size_t MAX_PENDING_QUICK_JOB_EVENTS = 16;

std::atomic<int64_t> g_quickJobsDisplayLimit{ 0 };

void SetQuickJobsDisplayLimit(int64_t newLimit)
{
    if (newLimit < 0)
        newLimit = 0;

    if (newLimit > MAX_QUICK_JOBS)
        newLimit = MAX_QUICK_JOBS;

    const int64_t previousLimit =
        g_quickJobsDisplayLimit.exchange(newLimit);

    if (previousLimit != newLimit)
    {
        char buffer[256];

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ LIMIT] Display limit changed: %lld -> %lld",
            static_cast<long long>(previousLimit),
            static_cast<long long>(newLimit)
        );

        LogMessage(SPF_LOG_INFO, buffer);
    }
}

// Caller must hold g_progressMutex.
// Limit = permanent unlocks + unused temporary ones.

static int64_t CalculateQuickJobsLimitLocked()
{
    int64_t total =
        g_permanentQuickJobs +
        g_temporaryQuickJobsAvailable;

    if (total < 0)
        total = 0;

    if (total > MAX_QUICK_JOBS)
        total = MAX_QUICK_JOBS;

    return total;
}

// Only records when the Quick Job selection marker is logged.
void OnQuickJobGameLogLine(const char* message, void* /*userData*/)
{
    if (!g_acceptQuickJobLogEvents.load(std::memory_order_acquire) || !message)
        return;

    // A change of on_job alone does not identify a Quick Job.
    if (!std::strstr(message, "[job selection]"))
        return;

    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_quickJobEventMutex);
    g_pendingQuickJobSelections.push_back(now);

    while (g_pendingQuickJobSelections.size() > MAX_PENDING_QUICK_JOB_EVENTS)
        g_pendingQuickJobSelections.pop_front();
}

// GameLog and telemetry can arrive in either order. Both are queued and matched
// in OnUpdate if they are at most 5 s apart.
static void QueueMissionStartForQuickJobMatching()
{
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_quickJobEventMutex);
    g_pendingMissionStarts.push_back(now);

    while (g_pendingMissionStarts.size() > MAX_PENDING_QUICK_JOB_EVENTS)
        g_pendingMissionStarts.pop_front();
}

void ProcessPendingQuickJobConsumptions()
{
    const auto now = std::chrono::steady_clock::now();
    bool hasConfirmedQuickJobStart = false;

    {
        std::lock_guard<std::mutex> lock(g_quickJobEventMutex);

        while (!g_pendingQuickJobSelections.empty() &&
            now - g_pendingQuickJobSelections.front() > QUICK_JOB_EVENT_MATCH_WINDOW)
        {
            g_pendingQuickJobSelections.pop_front();
        }

        while (!g_pendingMissionStarts.empty() &&
            now - g_pendingMissionStarts.front() > QUICK_JOB_EVENT_MATCH_WINDOW)
        {
            g_pendingMissionStarts.pop_front();
        }

        for (auto selection = g_pendingQuickJobSelections.begin();
            selection != g_pendingQuickJobSelections.end();
            ++selection)
        {
            bool matchedThisSelection = false;

            for (auto start = g_pendingMissionStarts.begin();
                start != g_pendingMissionStarts.end();
                ++start)
            {
                const auto difference = (*selection > *start)
                    ? (*selection - *start)
                    : (*start - *selection);

                if (difference <= QUICK_JOB_EVENT_MATCH_WINDOW)
                {
                    g_pendingMissionStarts.erase(start);
                    g_pendingQuickJobSelections.erase(selection);
                    hasConfirmedQuickJobStart = true;
                    matchedThisSelection = true;
                    break;
                }
            }

            if (matchedThisSelection)
                break; // The iterators are now invalid.
        }
    }

    if (!hasConfirmedQuickJobStart)
        return;

    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;
    int64_t newLimit = 0;
    bool consumed = false;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        if (g_temporaryQuickJobsAvailable > 0)
        {
            --g_temporaryQuickJobsAvailable;
            consumed = true;
        }

        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
        newLimit = CalculateQuickJobsLimitLocked();
    }

    if (!consumed)
        return;

    SetQuickJobsDisplayLimit(newLimit);

    if (!SavePluginState())
    {
        LogMessage(SPF_LOG_WARN,
            "[AP STATE] Could not persist confirmed temporary Quick Job consumption");
    }

    char buffer[288];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ JOB] Temporary Quick Job consumed | ConfirmedBy=GameLog+on_job | Permanent=%lld | TemporaryAvailable=%lld | DisplayLimit=%lld",
        static_cast<long long>(permanentCount),
        static_cast<long long>(temporaryCount),
        static_cast<long long>(newLimit)
    );
    LogMessage(SPF_LOG_INFO, buffer);
}

// Tracks job start and end. Does not consume a temporary Quick Job by itself:
// on_job is shared by several job markets.
void HandleJobStateChange(bool currentOnJob, const char* source)
{
    bool firstState = false;
    bool jobStarted = false;
    bool jobEnded = false;

    int64_t newLimit = 0;
    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // The first state is only a baseline, so an active job is not seen as new.
        if (!g_jobStateInitialized)
        {
            g_jobStateInitialized = true;
            g_previousOnJob = currentOnJob;
            firstState = true;
        }
        else if (currentOnJob != g_previousOnJob)
        {
            jobStarted = (!g_previousOnJob && currentOnJob);
            jobEnded = (g_previousOnJob && !currentOnJob);
            g_previousOnJob = currentOnJob;
        }

        newLimit = CalculateQuickJobsLimitLocked();
        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
    }

    if (firstState)
    {
        char buffer[192];
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Initial job state | on_job=%s | source=%s",
            currentOnJob ? "true" : "false",
            source ? source : "unknown"
        );
        LogMessage(SPF_LOG_INFO, buffer);
        return;
    }

    if (!jobStarted && !jobEnded)
        return;

    if (jobStarted)
    {
        QueueMissionStartForQuickJobMatching();

        if (!RefreshActiveJobConstantsSnapshot())
        {
            LogMessage(SPF_LOG_WARN,
                "[DELIVERY CITY] Could not snapshot SPF job source/destination at mission start");
        }
    }

    char buffer[320];

    if (jobStarted)
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Mission started | TemporaryAvailable=%lld | DisplayLimit=%lld | Source=%s | awaiting Quick Job selection confirmation",
            static_cast<long long>(temporaryCount),
            static_cast<long long>(newLimit),
            source ? source : "unknown"
        );
    }
    else
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Mission ended | Permanent=%lld | "
            "TemporaryAvailable=%lld | DisplayLimit=%lld | Source=%s",
            static_cast<long long>(permanentCount),
            static_cast<long long>(temporaryCount),
            static_cast<long long>(newLimit),
            source ? source : "unknown"
        );
    }

    LogMessage(SPF_LOG_INFO, buffer);
}