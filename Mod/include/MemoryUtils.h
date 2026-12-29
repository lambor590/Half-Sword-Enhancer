#pragma once

#include <cstdint>

namespace MemoryUtils {
    [[nodiscard]] bool PlaceHook(uintptr_t addressToHook, uintptr_t destinationAddress, uintptr_t* returnAddress);
    void Unhook(uintptr_t hookedAddress);

    /// Builds an entry to `function` from the module's file on disk, which skips every inline hook placed on it by
    /// other software. Returns 0 when that is not possible. Release it with DestroyUnhookedEntry.
    [[nodiscard]] uintptr_t CreateUnhookedEntry(uintptr_t function);
    void DestroyUnhookedEntry(uintptr_t entry) noexcept;
}
