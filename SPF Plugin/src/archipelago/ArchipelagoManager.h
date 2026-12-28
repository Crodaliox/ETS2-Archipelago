#pragma once

#include "core/Platform.h"
#include <atomic>

// Pont TCP avec le client Python (thread dédié).
extern std::atomic<bool> g_bridgeStop;
extern std::atomic<bool> g_bridgeConnected;

bool BridgeSendAll(SOCKET socketHandle, const char* data, int length);
void StartArchipelagoBridge();
void StopArchipelagoBridge();
