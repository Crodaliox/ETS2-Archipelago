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

std::mutex g_uiNotificationMutex;
std::deque<PendingUiNotification> g_pendingUiNotifications;
static constexpr size_t MAX_PENDING_UI_NOTIFICATIONS = 64;

void EnqueueUiNotification(
    const std::string& notification,
    UiNotificationType type
)
{
    if (notification.empty())
        return;

    size_t pendingCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_uiNotificationMutex);

        // Keep the queue bounded. When full, discard the oldest pending
        // notification so newer Archipelago item notifications can pass.
        if (g_pendingUiNotifications.size() >= MAX_PENDING_UI_NOTIFICATIONS)
            g_pendingUiNotifications.pop_front();

        g_pendingUiNotifications.push_back({ notification, type });
        pendingCount = g_pendingUiNotifications.size();
    }

    char buffer[160]{};

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP UI] Notification queued | Pending=%llu",
        static_cast<unsigned long long>(pendingCount)
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// Queue the skill warning only after both conditions are met:
// - SPF has reported that the game world is ready;
// - ETS2 has reported a level transition to level 1 or higher.
// Calls from initialization/internal game paths are collapsed by a short cooldown.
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
    const std::string& sourceLocationName
)
{
    if (itemName.empty())
        return;

    std::string notification =
        "ITEM RECEIVED\n" + itemName;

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

    EnqueueUiNotification(notification);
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

    // Emit one short success notification only when the complete connection
    // transitions from unavailable to ready. It is intentionally not persistent.
    static bool wasFullyConnected = false;

    // State 1: the local Python bridge is unavailable.
    // State 2: the bridge is available, but no slot has connected yet.
    // State 3: a previously connected Archipelago server was disconnected.
    const bool shouldShowBridgeWarning = !bridgeConnected;
    const bool shouldShowSlotWarning =
        bridgeConnected && !slotConnected && !serverWasDisconnected;
    const bool shouldShowServerDisconnectedWarning =
        bridgeConnected && !slotConnected && serverWasDisconnected;

    // Hide warnings whose conditions have been resolved.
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

    // Show one permanent warning for each unresolved state. Duration 0.0f
    // means the notification remains until UI_HideNotification is called.
    if (shouldShowBridgeWarning && !g_bridgeDisconnectedWarningHandle)
    {
        static constexpr const char* MESSAGE =
            "Archipelago ETS2 client is not connected. Start the Euro Truck Simulator 2 Archipelago client.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        g_bridgeDisconnectedWarningHandle = ui->UI_ShowNotification(&params);
        if (g_bridgeDisconnectedWarningHandle)
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Showing persistent warning: Archipelago ETS2 client is not connected");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not create persistent bridge-disconnected warning");
        }
    }

    if (shouldShowSlotWarning && !g_slotDisconnectedWarningHandle)
    {
        static constexpr const char* MESSAGE =
            "SPF bridge is connected, but no Archipelago server is connected. Connect the Archipelago client to your archipelago server.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        g_slotDisconnectedWarningHandle = ui->UI_ShowNotification(&params);
        if (g_slotDisconnectedWarningHandle)
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Showing persistent warning: Archipelago slot is not connected");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not create persistent slot-disconnected warning");
        }
    }


    if (shouldShowServerDisconnectedWarning && !g_archipelagoServerDisconnectedWarningHandle)
    {
        static constexpr const char* MESSAGE =
            "Connection to the Archipelago server was lost. Reconnect the Archipelago client to your server.";

        SPF_Notification_Params params{};
        params.type = SPF_NOTIFICATION_WARNING;
        params.message = MESSAGE;
        params.mode = SPF_NOTIF_MODE_STACK;
        params.duration = 0.0f;
        params.r = 0.0f;
        params.g = 0.0f;
        params.b = 0.0f;
        params.a = 0.0f;
        params.custom_icon = nullptr;

        g_archipelagoServerDisconnectedWarningHandle = ui->UI_ShowNotification(&params);
        if (g_archipelagoServerDisconnectedWarningHandle)
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Showing persistent warning: Archipelago server connection was lost");
        }
        else
        {
            LogMessage(SPF_LOG_ERROR,
                "[AP UI] Could not create persistent Archipelago server-disconnected warning");
        }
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
        if (handle)
        {
            LogMessage(SPF_LOG_INFO,
                "[AP UI] Full Archipelago connection established; success notification shown");
        }
        else
        {
            LogMessage(SPF_LOG_WARN,
                "[AP UI] Could not create full-connection success notification");
        }
    }

    wasFullyConnected = fullyConnected;
}

// True when the foreground window belongs to the ETS2 process.
static bool IsGameInForeground()
{
    const HWND foreground = GetForegroundWindow();
    if (!foreground)
        return false;

    DWORD processId = 0;
    GetWindowThreadProcessId(foreground, &processId);
    return processId == GetCurrentProcessId();
}

static void DrawNotificationPump(
    SPF_UI_API* ui,
    void* /*userData*/
)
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

        LogMessage(
            SPF_LOG_INFO,
            "[AP UI] Notification draw callback is running"
        );
    }

    apiWarningLogged = false;

    // Connection warnings are persistent and state-driven; reconcile them on
    // every UI frame, independently of the temporary notification queue.
    UpdateConnectionStateWarnings(ui);

    // A notification expires 5 s after creation, even if nobody sees it.
    // Keep item notifications queued while the player is in another window.
    if (!IsGameInForeground())
        return;

    static auto nextNotificationAt =
        std::chrono::steady_clock::time_point{};

    const auto now = std::chrono::steady_clock::now();

    if (now < nextNotificationAt)
        return;

    PendingUiNotification notification;
    size_t remainingAfterDequeue = 0;

    {
        std::lock_guard<std::mutex> lock(g_uiNotificationMutex);

        if (g_pendingUiNotifications.empty())
            return;

        notification = std::move(g_pendingUiNotifications.front());
        g_pendingUiNotifications.pop_front();
        remainingAfterDequeue = g_pendingUiNotifications.size();
    }

    char dispatchBuffer[256]{};
    std::snprintf(
        dispatchBuffer,
        sizeof(dispatchBuffer),
        "[AP UI DEBUG] Dispatching notification | Type=%d | Length=%llu | Remaining=%llu",
        static_cast<int>(notification.type),
        static_cast<unsigned long long>(notification.message.size()),
        static_cast<unsigned long long>(remainingAfterDequeue)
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

    const SPF_Notification_Handle handle =
        ui->UI_ShowNotification(&params);

    if (!handle)
    {
		// SPF UI failed to create the notification. Requeue it for a retry after a short delay.
        size_t pendingCount = 0;

        {
            std::lock_guard<std::mutex> lock(g_uiNotificationMutex);

            g_pendingUiNotifications.push_front(
                std::move(notification)
            );

            pendingCount = g_pendingUiNotifications.size();
        }

        nextNotificationAt =
            now + std::chrono::milliseconds(1500);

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

    char successBuffer[192]{};
    std::snprintf(
        successBuffer,
        sizeof(successBuffer),
        "[AP UI] SPF notification created successfully | Type=%d | Length=%llu",
        static_cast<int>(notification.type),
        static_cast<unsigned long long>(notification.message.size())
    );
    LogMessage(SPF_LOG_INFO, successBuffer);

	// Next notification can be dispatched after a short delay, to avoid flooding the SPF UI with too many notifications at once.
    nextNotificationAt =
        now + std::chrono::milliseconds(650);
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

	// Visibility is controlled by the draw callback; force the window visible to ensure that the draw callback is invoked.
    if (ui->UI_GetWindowHandle && ui->UI_SetVisibility)
    {
        SPF_Window_Handle* window = ui->UI_GetWindowHandle(
            PLUGIN_NAME,
            UI_NOTIFICATION_WINDOW_ID
        );

        if (window)
        {
            ui->UI_SetVisibility(window, true);

            LogMessage(
                SPF_LOG_INFO,
                "[AP UI] Notification pump window forced visible"
            );
        }
        else
        {
            LogMessage(
                SPF_LOG_ERROR,
                "[AP UI] Could not retrieve notification pump window"
            );
        }
    }

    LogMessage(
        SPF_LOG_INFO,
        "[AP UI] Archipelago item notification overlay registered"
    );
}
