#pragma once


// windows.h is included here to avoid conflicts with winsock2.h, which is included in Platform.h. This header should be included before any other headers that include windows.h.
#include <winsock2.h>
#include <ws2tcpip.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
