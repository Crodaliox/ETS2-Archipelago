#pragma once

#include "core/Platform.h"
#include <SPF_Hooks_API.h>
#include <cstddef>
#include <cstdint>

bool IsReadableRange(uintptr_t address, size_t size);
bool IsExecutableAddress(uintptr_t address);
bool ReadMemoryInt64(const SPF_Hooks_API* hooks, uintptr_t address, int64_t& value);
