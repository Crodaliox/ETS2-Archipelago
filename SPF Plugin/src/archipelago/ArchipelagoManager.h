#pragma once

#include "core/Platform.h"
#include <atomic>

// Bridge TCP with python client
extern std::atomic<bool> g_bridgeStop;
extern std::atomic<bool> g_bridgeConnected;

bool BridgeSendAll(SOCKET socketHandle, const char* data, int length);
void StartArchipelagoBridge();
void StopArchipelagoBridge();
