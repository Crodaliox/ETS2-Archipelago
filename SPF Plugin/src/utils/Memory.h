#pragma once

#include "core/Platform.h"
#include <SPF_Hooks_API.h>
#include <cstddef>
#include <cstdint>

// Utility functions for reading memory from the game process. These functions are used to read values from the game's memory space, which is necessary for certain plugin features that require access to game state information.
bool IsReadableRange(uintptr_t address, size_t size);
bool IsExecutableAddress(uintptr_t address);
bool ReadMemoryInt64(const SPF_Hooks_API* hooks, uintptr_t address, int64_t& value);
