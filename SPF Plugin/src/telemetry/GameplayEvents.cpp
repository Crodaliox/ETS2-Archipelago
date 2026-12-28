#include "telemetry/GameplayEvents.h"

#include "jobs/DeliveryManager.h"
#include "telemetry/TelemetryManager.h"
#include "utils/Logger.h"
#include <cstring>
#include <mutex>

// ============================================================
// TELEMETRY CALLBACK: GAMEPLAY EVENTS
// ============================================================

void OnGameplayEvent(
    const char* event_id,
    const SPF_GameplayEvents* data,
    void* user_data
)
{
    //FlushBridgeLogs();
    if (!event_id || !data)
        return;

    if (std::strcmp(event_id, "job.delivered") != 0)
        return;

    // Une livraison terminée déclenche le check de livraison habituel.
    QueueDeliveryLocationCheck();

    SPF_JobConstants deliveredJob{};
    bool haveDeliveredJobConstants = false;
    {
        std::lock_guard<std::mutex> lock(g_jobConstantsMutex);
        if (g_activeJobConstantsValid)
        {
            deliveredJob = g_activeJobConstants;
            haveDeliveredJobConstants = true;
        }
    }

    // Fallback au snapshot direct si le callback des constantes n'a pas encore fourni de données.
    if (!haveDeliveredJobConstants)
    {
        haveDeliveredJobConstants = RefreshActiveJobConstantsSnapshot();
        if (haveDeliveredJobConstants)
        {
            std::lock_guard<std::mutex> lock(g_jobConstantsMutex);
            deliveredJob = g_activeJobConstants;
        }
    }

    if (haveDeliveredJobConstants)
    {
        QueueDeliveryCityLocationChecks(deliveredJob);
    }
    else
    {
        LogMessage(SPF_LOG_WARN,
            "[DELIVERY CITY] No SPF_JobConstants snapshot available for this completed delivery");
    }

    if (!g_formattingAPI)
        return;

    const auto& delivery = data->job_delivered;
    char buffer[512];

    g_formattingAPI->Fmt_Format(
        buffer,
        sizeof(buffer),
        "========== DELIVERY DETECTED ==========\n"
        "Revenue: %lld EUR\n"
        "XP earned: %d\n"
        "Cargo damage: %.1f%%\n"
        "Distance: %.1f km\n"
        "Delivery time: %u in-game minutes\n"
        "Auto parking: %s\n"
        "Auto loading: %s\n"
        "=======================================",
        static_cast<long long>(delivery.revenue),
        static_cast<int>(delivery.earned_xp),
        static_cast<double>(delivery.cargo_damage * 100.0f),
        static_cast<double>(delivery.distance_km),
        static_cast<unsigned int>(delivery.delivery_time),
        delivery.auto_park_used ? "Yes" : "No",
        delivery.auto_load_used ? "Yes" : "No"
    );

    LogMessage(SPF_LOG_INFO, buffer);
}
