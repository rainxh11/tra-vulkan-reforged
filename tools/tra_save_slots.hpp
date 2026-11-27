#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace tra::saves {
inline constexpr uint32_t capacity = 100;
inline constexpr uint32_t layoutDelta = 50 * 0x37c;
struct SlotPatch { uint32_t rva, before, after, bytes; };
#include "tra_save_slots_patch.inc"

// Validate the complete layout before changing anything. Acquire write access to
// every affected page first so a protection failure cannot leave a mixed layout.
inline bool install()
{
    auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    struct Page { uint8_t* address; DWORD protection = 0; };
    std::vector<Page> pages;
    for (const auto& patch : slotPatches) {
        auto site = base + patch.rva;
        MEMORY_BASIC_INFORMATION wordRegion{};
        if (!VirtualQuery(site, &wordRegion, sizeof(wordRegion)) || wordRegion.AllocationBase != base ||
            wordRegion.State != MEM_COMMIT || wordRegion.RegionSize < patch.bytes ||
            site - static_cast<uint8_t*>(wordRegion.BaseAddress) > wordRegion.RegionSize - patch.bytes)
            return false;
        uint32_t current = 0;
        std::memcpy(&current, site, patch.bytes);
        if (current != patch.before)
            return false;
        for (auto address = uintptr_t(site) & ~(uintptr_t(system.dwPageSize) - 1);
             address <= (uintptr_t(site + patch.bytes - 1) & ~(uintptr_t(system.dwPageSize) - 1));
             address += system.dwPageSize) {
            auto pointer = reinterpret_cast<uint8_t*>(address);
            if (std::none_of(pages.begin(), pages.end(), [pointer](auto p) { return p.address == pointer; })) {
                MEMORY_BASIC_INFORMATION region{};
                if (!VirtualQuery(pointer, &region, sizeof(region)) || region.AllocationBase != base || region.State != MEM_COMMIT)
                    return false;
                pages.push_back({pointer});
            }
        }
    }
    size_t acquired = 0;
    for (; acquired < pages.size(); ++acquired) {
        auto& page = pages[acquired];
        if (!VirtualProtect(page.address, system.dwPageSize, PAGE_EXECUTE_READWRITE, &page.protection)) {
            for (size_t index = 0; index < acquired; ++index) {
                DWORD ignored;
                VirtualProtect(pages[index].address, system.dwPageSize, pages[index].protection, &ignored);
            }
            return false;
        }
    }
    for (const auto& patch : slotPatches)
        std::memcpy(base + patch.rva, &patch.after, patch.bytes);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    for (auto& page : pages) {
        DWORD ignored;
        VirtualProtect(page.address, system.dwPageSize, page.protection, &ignored);
    }
    OutputDebugStringA("TRA: 100 manual save slots enabled; native save/profile formats preserved\n");
    return true;
}
}
