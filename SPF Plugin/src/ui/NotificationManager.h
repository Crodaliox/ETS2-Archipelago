#pragma once

#include <SPF_UI_API.h>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

using UiNotificationType = decltype(((SPF_Notification_Params*)nullptr)->type);

// Item notifications are tagged with their run-specific SPF session ID.
// Empty sessionId is reserved for global plugin warnings.
struct PendingUiNotification
{
    std::string message;
    UiNotificationType type;
    std::string sessionId;
};

inline constexpr const char* UI_NOTIFICATION_WINDOW_ID = "NotificationPump";

extern std::mutex g_uiNotificationMutex;
extern std::deque<PendingUiNotification> g_pendingUiNotifications;

void EnqueueUiNotification(
    const std::string& notification,
    UiNotificationType type = SPF_NOTIFICATION_SUCCESS,
    const std::string& sessionId = ""
);

void QueueSkillBlockWarningIfEligible(const char* source, uintptr_t callerAddress);
void QueueReceivedItemNotification(
    const std::string& itemName,
    const std::string& sourcePlayerName,
    const std::string& sourceLocationName,
    const std::string& sessionId
);
void OnRegisterUI(SPF_UI_API* ui);
