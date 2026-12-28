#pragma once

#include <SPF_UI_API.h>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

// Game notifications awaiting dispatch; saved with the plugin state. Access must be synchronized with g_uiNotificationMutex.
using UiNotificationType = decltype(((SPF_Notification_Params*)nullptr)->type);

struct PendingUiNotification
{
    std::string message;
    UiNotificationType type;
};

inline constexpr const char* UI_NOTIFICATION_WINDOW_ID = "NotificationPump";

extern std::mutex g_uiNotificationMutex;
extern std::deque<PendingUiNotification> g_pendingUiNotifications;

void EnqueueUiNotification(const std::string& notification, UiNotificationType type = SPF_NOTIFICATION_SUCCESS);
void QueueSkillBlockWarningIfEligible(const char* source, uintptr_t callerAddress);
void QueueReceivedItemNotification(const std::string& itemName, const std::string& sourcePlayerName, const std::string& sourceLocationName);
void OnRegisterUI(SPF_UI_API* ui);
