#pragma once

#include <SPF_TelemetryData.h>
#include <cstddef>

// Checks de livraison et objectif « villes livrées ».
void QueueDeliveryLocationCheck();
void QueueDeliveryCityLocationChecks(const SPF_JobConstants& jobConstants);
// Appeler avec g_progressMutex verrouillé.
size_t CountCompletedRequiredDeliveryCitiesLocked();
