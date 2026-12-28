#include "telemetry/TruckEvents.h"

#include <cmath>

std::atomic<double> g_truckX{ 0.0 };
std::atomic<double> g_truckZ{ 0.0 };
std::atomic<bool> g_hasTruckPosition{ false };

void OnTruckData(const SPF_TruckData* truckData, void* /*userData*/)
{
    if (!truckData)
        return;

    const double x = static_cast<double>(truckData->world_placement.position.x);
    const double z = static_cast<double>(truckData->world_placement.position.z);
    if (!std::isfinite(x) || !std::isfinite(z))
        return;

    g_truckX.store(x, std::memory_order_relaxed);
    g_truckZ.store(z, std::memory_order_relaxed);
    g_hasTruckPosition.store(true, std::memory_order_release);
}
