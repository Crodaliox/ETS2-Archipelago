#pragma once

#include <SPF_TelemetryData.h>
#include <cstddef>

// check if the delivery manager has completed all required delivery cities
void QueueDeliveryLocationCheck();
void QueueDeliveryCityLocationChecks(const SPF_JobConstants& jobConstants);
// call this with g_progressMutex already locked
size_t CountCompletedRequiredDeliveryCitiesLocked();
