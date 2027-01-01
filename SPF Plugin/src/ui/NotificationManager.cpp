#include "ui/NotificationManager.h"

#include "archipelago/ArchipelagoManager.h"
#include "core/Platform.h"
#include "core/PluginState.h"
#include "progression/SkillHooks.h"
#include "utils/Logger.h"
#include <chrono>
#include <cstdio>
#include <utility>

// Persistent connection-state warnings. These handles are created and hidden
// only from DrawNotificationPump, i.e. on the SPF UI thread.
static SPF_Notification_Handle g_bridgeDisconnectedWarningHandle = nullptr;
static SPF_Notification_Handle g_slotDisconnectedWarningHandle = nullptr;
static SPF_Notification_Handle g_archipelagoServerDisconnectedWarningHandle = nullptr;

static constexpr int64_t SKILL_BLOCK_WARNING_COOLDOWN_MS = 1000;
static constexpr size_t MAX_PENDING_UI_NOTIFICATIONS = 64;

std::mutex g_uiNotificationMutex;
std::deque<PendingUiNotification> g_pendingUiNotifications;

static std::string GetActiveNotificationSessionId()
{
    std::lock_guard<std::mutex> lock(g_progressMutex);
    return g_activeSessionId;
}

void EnqueueUiNotification(
    const std::string& notification,
    UiNotificationType type,
    const std::string& sessionId
)
{
    if (notification.empty())
        return;

    size_t pendingCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_uiNotificationMutex);
        if (g_pendingUiNotifications.size() >= MAX_PENDING_UI_NOTIFICATIONS)
            g_pendingUiNotifications.pop_front();

        g_pendingUiNotifications.push_back({ notification, type, sessionId });
        pendingCount = g_pendingUiNotifications.size();
    }

    char buffer[224]{};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP UI] Notification queued | Pending=%llu | Session=%s",
        static_cast<unsigned long long>(pendingCount),
        sessionId.empty() ? "global" : sessionId.c_str()
    );
    LogMessage(SPF_LOG_INFO, buffer);
}

void QueueSkillBlockWarningIfEligible(
    const char* source,
    uintptr_t callerAddress
)
{
    if (!g_gameWorldReady.load(std::memory_order_acquire))
        return;

    if (!g_skillBlockWarningArmed.load(std::memory_order_acquire))
        return;

    const int64_t nowMs = static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );

    int64_t previousMs = g_lastSkillBlockWarningAtMs.load(
        std::memory_order_relaxed
    );

    for (;;)
    {
        if (previousMs != 0 &&
            nowMs - previousMs < SKILL_BLOCK_WARNING_COOLDOWN_MS)
        {
            return;
        }

        if (g_lastSkillBlockWarningAtMs.compare_exchange_weak(
            previousMs,
            nowMs,
            std::memory_order_acq_rel,
            std::memory_order_relaxed
        ))
        {
            break;
        }
    }

    EnqueueUiNotification(
        "SKILL BLOCKED BY ARCHIPELAGO\n"
        "Skill upgrades are Archipelago items.\n"
        "Press ESC to leave this screen.",
        SPF_NOTIFICATION_WARNING
    );

    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(
        GetModuleHandleW(nullptr)
    );
    const uintptr_t callerRva =
        callerAddress >= gameBase ? callerAddress - gameBase : 0;

    char buffer[320]{};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[SKILL BLOCK] Warning queued | Source=%s | CallerRVA=0x%llX | Cooldown=%lldms",
        source ? source : "unknown",
        static_cast<unsigned long long>(callerRva),
        static_cast<long long>(SKILL_BLOCK_WARNING_COOLDOWN_MS)
    );
    LogMessage(SPF_LOG_INFO, buffer);
}

void QueueReceivedItemNotification(
    const std::string& itemName,
    const std::string& sourcePlayerName,
    const std::string& sourceLocationName,
    const std::string& sessionId
)
{
    if (itemName.empty() || sessionId.empty())
        return;

    std::string notification = "ITEM RECEIVED\n" + itemName;

    if (!sourcePlayerName.empty())
    {
        notification += "\nFrom: " + sourcePlayerName;
    }
    else if (sourceLocationName == "Starting inventory")
    {
        notification += "\nFrom: Starting inventory";
    }
    else
    {
        notification += "\nFrom: Unknown sender";
    }

    EnqueueUiNotification(notification, SPF_NOTIFICATION_SUCCESS, sessionId);
}

static void UpdateConnectionStateWarnings(SPF_UI_API* ui)
{
    if (!ui || !ui->UI_ShowNotification || !ui->UI_HideNotification)
        return;

    const bool bridgeConnected =
        g_bridgeConnected.load(std::memory_order_acquire);
    const bool slotConnected =
        g_apSlotReady.load(std::memory_order_acquire);
    const bool fullyConnected = bridgeConnected && slotConnected;
    const bool serverWasDisconnected =
        g_apServerDisconnectedAfterConnection.load(std::memory_order_acquire);

    static bool wasFullyConnected = false;

    const bool shouldShowBridgeWarning = !bridgeConnected;
    const bool shouldShowSlotWarning =
        bridgeConnected && !slotConnected && !serverWasDisconnected;
    const bool shouldShowServerDisconnectedWarning =
        bridgeConnected && !slotConnected && serverWasDisconnected;

    if (!shouldShowBridgeWarning && g_bridgeDisconnectedWarningHandle)
    {
        ui->UI_HideNotification(g_bridgeDisconnectedWarningHandle);
        g_bridgeDisconnectedWarningHandle = nullptr;
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Hidden bridge-disconnected warning; local bridge is connected");
    }

    if (!shouldShowSlotWarning && g_slotDisconnectedWarningHandle)
    {
        ui->UI_HideNotification(g_slotDisconnectedWarningHandle);
        g_slotDisconnectedWarningHandle = nullptr;
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Hidden initial slot-waiting warning; Archipelago slot connected or state changed");
    }

    if (!shouldShowServerDisconnectedWarning && g_archipelagoServerDisconnectedWarningHandle)
    {
        ui->UI_HideNotification(g_archipelagoServerDisconnectedWarningHandle);
        g_archipelagoServerDisconnectedWarningHandle = nullptr;
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Hidden Archipelago server-disconnected warning; server connection restored or bridge offline");
    }

    auto showPersistentWarning = [ui](
        SPF_Notification_Handle& handle,
        const char* message,
        const char* successLog,
        const char* failureLog)
    {
        if (handle)
            return;

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = message;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        handle = ui->UI_ShowNotification(&params);
        LogMessage(handle ? SPF_LOG_WARN : SPF_LOG_ERROR,
            handle ? successLog : failureLog);
    };

    if (shouldShowBridgeWarning)
    {
        showPersistentWarning(
            g_bridgeDisconnectedWarningHandle,
            "Archipelago ETS2 client is not connected. Start the Euro Truck Simulator 2 Archipelago client.",
            "[AP UI] Showing persistent warning: Archipelago ETS2 client is not connected",
            "[AP UI] Could not create persistent bridge-disconnected warning"
        );
    }

    if (shouldShowSlotWarning)
    {
        showPersistentWarning(
            g_slotDisconnectedWarningHandle,
            "SPF bridge is connected, but no Archipelago server is connected. Connect the Archipelago client to your Archipelago server.",
            "[AP UI] Showing persistent warning: Archipelago slot is not connected",
            "[AP UI] Could not create persistent slot-disconnected warning"
        );
    }

    if (shouldShowServerDisconnectedWarning)
    {
        showPersistentWarning(
            g_archipelagoServerDisconnectedWarningHandle,
            "Connection to the Archipelago server was lost. Reconnect the Archipelago client to your server.",
            "[AP UI] Showing persistent warning: Archipelago server connection was lost",
            "[AP UI] Could not create persistent Archipelago server-disconnected warning"
        );
    }

    if (fullyConnected && !wasFullyConnected)
    {
        static constexpr const char* MESSAGE =
            "Archipelago is fully connected. The SPF bridge and Archipelago server are ready.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_SUCCESS;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 5.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        const SPF_Notification_Handle handle = ui->UI_ShowNotification(&params);
        LogMessage(handle ? SPF_LOG_INFO : SPF_LOG_WARN,
            handle
                ? "[AP UI] Full Archipelago connection established; success notification shown"
                : "[AP UI] Could not create full-connection success notification");
    }

    wasFullyConnected = fullyConnected;
}

static bool IsGameInForeground()
{
    const HWND foreground = GetForegroundWindow();
    if (!foreground)
        return false;

    DWORD processId = 0;
    GetWindowThreadProcessId(foreground, &processId);
    return processId == GetCurrentProcessId();
}

static void DrawNotificationPump(SPF_UI_API* ui, void* /*userData*/)
{
    static bool callbackLogged = false;
    static bool apiWarningLogged = false;

    if (!ui || !ui->UI_ShowNotification || !ui->UI_HideNotification)
    {
        if (!apiWarningLogged)
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP UI] UI_ShowNotification or UI_HideNotification unavailable in draw callback"
            );
            apiWarningLogged = true;
        }
        return;
    }

    if (!callbackLogged)
    {
        callbackLogged = true;
        LogMessage(SPF_LOG_INFO, "[AP UI] Notification draw callback is running");
    }
    apiWarningLogged = false;

    UpdateConnectionStateWarnings(ui);

    // Keep temporary notifications queued while ETS2 is not foregrounded.
    if (!IsGameInForeground())
        return;

    static auto nextNotificationAt = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now < nextNotificationAt)
        return;

    PendingUiNotification notification{};
    size_t remainingAfterDequeue = 0;
    bool foundCurrentNotification = false;

    // Discard notifications belonging to a save that is no longer active.
    // Global warnings (empty sessionId) remain valid across run switches.
    while (true)
    {
        const std::string activeSessionId = GetActiveNotificationSessionId();
        bool havePending = false;
        {
            std::lock_guard<std::mutex> lock(g_uiNotificationMutex);
            if (!g_pendingUiNotifications.empty())
            {
                notification = std::move(g_pendingUiNotifications.front());
                g_pendingUiNotifications.pop_front();
                remainingAfterDequeue = g_pendingUiNotifications.size();
                havePending = true;
            }
        }

        if (!havePending)
            return;

        if (!notification.sessionId.empty() &&
            notification.sessionId != activeSessionId)
        {
            char staleBuffer[320]{};
            std::snprintf(
                staleBuffer,
                sizeof(staleBuffer),
                "[AP UI] Dropped stale notification | NotificationSession=%s | ActiveSession=%s",
                notification.sessionId.c_str(),
                activeSessionId.empty() ? "none" : activeSessionId.c_str()
            );
            LogMessage(SPF_LOG_INFO, staleBuffer);
            continue;
        }

        foundCurrentNotification = true;
        break;
    }

    if (!foundCurrentNotification)
        return;

    // Check once more immediately before dispatch in case a run switch happened
    // between dequeue and UI handling.
    if (!notification.sessionId.empty() &&
        notification.sessionId != GetActiveNotificationSessionId())
    {
        LogMessage(SPF_LOG_INFO,
            "[AP UI] Dropped item notification because the active run changed before display");
        return;
    }

    char dispatchBuffer[320]{};
    std::snprintf(
        dispatchBuffer,
        sizeof(dispatchBuffer),
        "[AP UI DEBUG] Dispatching notification | Type=%d | Length=%llu | Remaining=%llu | Session=%s",
        static_cast<int>(notification.type),
        static_cast<unsigned long long>(notification.message.size()),
        static_cast<unsigned long long>(remainingAfterDequeue),
        notification.sessionId.empty() ? "global" : notification.sessionId.c_str()
    );
    LogMessage(SPF_LOG_INFO, dispatchBuffer);

    SPF_Notification_Params params{};
    params.type = notification.type;
    params.message = notification.message.c_str();
    params.mode = SPF_NOTIF_MODE_STACK;
    params.duration = 5.0f;
    params.r = 0.0f;
    params.g = 0.0f;
    params.b = 0.0f;
    params.a = 0.0f;
    params.custom_icon = nullptr;

    const SPF_Notification_Handle handle = ui->UI_ShowNotification(&params);
    if (!handle)
    {
        size_t pendingCount = 0;
        {
            std::lock_guard<std::mutex> lock(g_uiNotificationMutex);
            if (g_pendingUiNotifications.size() >= MAX_PENDING_UI_NOTIFICATIONS)
                g_pendingUiNotifications.pop_back();
            g_pendingUiNotifications.push_front(std::move(notification));
            pendingCount = g_pendingUiNotifications.size();
        }

        nextNotificationAt = now + std::chrono::milliseconds(1500);
        char buffer[192]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[AP UI] SPF notification failed | Pending=%llu | Retry scheduled",
            static_cast<unsigned long long>(pendingCount)
        );
        LogMessage(SPF_LOG_WARN, buffer);
        return;
    }

    LogMessage(SPF_LOG_INFO,
        "[AP UI] SPF notification created successfully");
    nextNotificationAt = now + std::chrono::milliseconds(650);
}

void OnRegisterUI(SPF_UI_API* ui)
{
    LogMessage(SPF_LOG_INFO, "[AP UI DEBUG] OnRegisterUI invoked");

    if (!ui || !ui->UI_RegisterDrawCallbackWithFlags)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP UI] SPF UI API or draw callback registration unavailable"
        );
        return;
    }

    const SPF_WindowFlags flags = static_cast<SPF_WindowFlags>(
        SPF_WINDOW_FLAG_NO_TITLE_BAR |
        SPF_WINDOW_FLAG_NO_RESIZE |
        SPF_WINDOW_FLAG_NO_MOVE |
        SPF_WINDOW_FLAG_NO_SCROLLBAR |
        SPF_WINDOW_FLAG_NO_COLLAPSE |
        SPF_WINDOW_FLAG_NO_BACKGROUND |
        SPF_WINDOW_FLAG_NO_SAVED_SETTINGS |
        SPF_WINDOW_FLAG_NO_MOUSE_INPUTS
    );

    ui->UI_RegisterDrawCallbackWithFlags(
        PLUGIN_NAME,
        UI_NOTIFICATION_WINDOW_ID,
        DrawNotificationPump,
        nullptr,
        flags
    );

    LogMessage(SPF_LOG_INFO, "[AP UI DEBUG] Draw callback registration requested");

    if (ui->UI_GetWindowHandle && ui->UI_SetVisibility)
    {
        SPF_Window_Handle* window = ui->UI_GetWindowHandle(
            PLUGIN_NAME,
            UI_NOTIFICATION_WINDOW_ID
        );

        if (window)
        {
            ui->UI_SetVisibility(window, true);
            LogMessage(SPF_LOG_INFO,
                "[AP UI] Notification pump window forced visible");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not retrieve notification pump window");
        }
    }

    LogMessage(SPF_LOG_INFO,
        "[AP UI] Archipelago item notification overlay registered");
}
