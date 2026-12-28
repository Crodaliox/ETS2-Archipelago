#pragma once

#include <SPF_TelemetryData.h>
#include <atomic>

// Dernière position connue du camion.
extern std::atomic<double> g_truckX;
extern std::atomic<double> g_truckZ;
extern std::atomic<bool> g_hasTruckPosition;

void OnTruckData(const SPF_TruckData* truckData, void* userData);
