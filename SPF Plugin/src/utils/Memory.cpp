#include "utils/Memory.h"


bool IsReadableRange(uintptr_t address, size_t size)
{
    if (!address || size == 0)
        return false;

    MEMORY_BASIC_INFORMATION mbi{};

    if (VirtualQuery(
        reinterpret_cast<LPCVOID>(address),
        &mbi,
        sizeof(mbi)) != sizeof(mbi))
    {
        return false;
    }

    if (mbi.State != MEM_COMMIT)
        return false;

    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        return false;

    const DWORD protection = mbi.Protect & 0xFF;

    if (protection != PAGE_READONLY &&
        protection != PAGE_READWRITE &&
        protection != PAGE_WRITECOPY &&
        protection != PAGE_EXECUTE_READ &&
        protection != PAGE_EXECUTE_READWRITE &&
        protection != PAGE_EXECUTE_WRITECOPY)
    {
        return false;
    }

    const uintptr_t regionStart =
        reinterpret_cast<uintptr_t>(mbi.BaseAddress);

    const uintptr_t regionEnd =
        regionStart + mbi.RegionSize;

    if (address < regionStart || address > regionEnd)
        return false;

    return size <= regionEnd - address;
}

bool IsExecutableAddress(uintptr_t address)
{
    if (!address)
        return false;

    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(
        reinterpret_cast<LPCVOID>(address),
        &mbi,
        sizeof(mbi)) != sizeof(mbi))
    {
        return false;
    }

    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        return false;

    const DWORD protection = mbi.Protect & 0xFF;
    return protection == PAGE_EXECUTE ||
        protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE ||
        protection == PAGE_EXECUTE_WRITECOPY;
}

// ============================================================
// MEMORY READING
// ============================================================

bool ReadMemoryInt64(
    const SPF_Hooks_API* hooks,
    uintptr_t address,
    int64_t& value
)
{
    if (!hooks ||
        !hooks->Memory_IsValidAddress ||
        !hooks->Memory_ReadInt64)
    {
        return false;
    }

    if (!hooks->Memory_IsValidAddress(address))
        return false;

    value = hooks->Memory_ReadInt64(address);
    return true;
}
