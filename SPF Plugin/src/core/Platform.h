#pragma once


// winsock2.h doit toujours être inclus avant windows.h.
#include <winsock2.h>
#include <ws2tcpip.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
