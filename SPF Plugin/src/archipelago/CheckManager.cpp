#include "archipelago/CheckManager.h"

#include "archipelago/ArchipelagoManager.h"
#include "core/PluginState.h"
#include "utils/Config.h"
#include "utils/Json.h"
#include "utils/Logger.h"
#include <algorithm>
#include <vector>

std::mutex g_locationCheckMutex;
std::deque<PendingLocationCheck> g_pendingLocationChecks;

// ============================================================
// SEND PENDING LOCATION CHECKS
// ============================================================

bool SendPendingLocationChecks(SOCKET socketHandle)
{
    std::vector<std::string> messages;

    const auto now = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        for (auto& check : g_pendingLocationChecks)
        {
            if (now >= check.nextAttempt)
            {
                // Éviter les renvois trop fréquents si Python
                // n'a pas encore répondu.
                check.nextAttempt =
                    now + std::chrono::seconds(5);

                messages.push_back(check.jsonLine);
            }
        }
    }

    for (const auto& message : messages)
    {
        if (!BridgeSendAll(
            socketHandle,
            message.c_str(),
            static_cast<int>(message.size())
        ))
        {
            LogMessage(
                SPF_LOG_WARN,
                "[AP CHECK] Failed to send location check"
            );

            return false;
        }

        LogMessage(
            SPF_LOG_INFO,
            "[AP CHECK] Location check sent to Python"
        );
    }

    // Keep retrying until Python acknowledges the goal. The event is idempotent:
    // mark_goal_complete() persists the result and safely accepts repeated requests.
    if (g_deliveryCityGoalCompletionPending.load(std::memory_order_acquire))
    {
        static auto nextGoalAttempt =
            (std::chrono::steady_clock::time_point::min)();
        const auto goalNow = std::chrono::steady_clock::now();
        if (goalNow >= nextGoalAttempt)
        {
            const std::string goalMessage =
                std::string("{\"type\":\"goal_complete\",\"event_id\":\"") +
                DELIVERY_CITY_GOAL_EVENT_ID + "\"}\n";

            if (!BridgeSendAll(
                socketHandle,
                goalMessage.c_str(),
                static_cast<int>(goalMessage.size())
            ))
            {
                LogMessage(SPF_LOG_WARN,
                    "[AP GOAL] Failed to send goal completion; reconnect/retry will follow");
                return false;
            }

            nextGoalAttempt = goalNow + std::chrono::seconds(5);
            LogMessage(SPF_LOG_INFO,
                "[AP GOAL] Goal completion sent to Python; waiting for acknowledgement");
        }
    }

    return true;
}

// ============================================================
// LOCATION ACK HANDLING
// ============================================================

void HandleLocationAck(const std::string& message)
{
    const std::string eventId =
        GetJsonStringField(message, "event_id");

    bool accepted = false;

    if (eventId.empty() ||
        !GetJsonBoolField(message, "accepted", accepted))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Invalid location acknowledgement"
        );
        return;
    }

    bool found = false;

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        auto it = std::find_if(
            g_pendingLocationChecks.begin(),
            g_pendingLocationChecks.end(),
            [&eventId](const PendingLocationCheck& check)
            {
                return check.eventId == eventId;
            }
        );

        if (it == g_pendingLocationChecks.end())
            return;

        found = true;

        if (accepted)
        {
            g_pendingLocationChecks.erase(it);
        }
        else
        {
            it->nextAttempt =
                std::chrono::steady_clock::now() +
                std::chrono::seconds(3);
        }
    }

    if (found && !SavePluginState())
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP CHECK] Failed to persist location acknowledgement state"
        );
    }

    if (found && accepted)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[AP CHECK] Location accepted by Python; no toast shown (item receipts have their own notification)"
        );
    }
    else if (found)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Location rejected by Python; retry scheduled"
        );
    }
}
