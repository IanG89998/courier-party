// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

// A save keeps an inventory entry's item by its form ID only. Items made with TempCloneForm (the Co-op Teleporter) are
// never written to the save, so their entries come back as IDs nothing owns. While loading, the game hands created IDs
// to new forms (levelled NPCs' bases), so such an entry can come back as an NPC's base; when the load then deletes
// that base, the entry points at freed memory and the game crashes in ExtraDataList::InitLoadGame
// (FalloutNV.exe+2D00B). An entry whose form can't be in an inventory is dropped here, as the game drops one whose
// form is gone.

#include "game/load_items.h"

#include "coop/call_scan.h"
#include "game/addresses.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/NiTypes.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace game
{
    namespace
    {
        using LoadItemFn = void(__thiscall*)(void* item, void* buffer);
        LoadItemFn g_next = nullptr;
        std::atomic<uint32_t> g_dropped{0};

        void __fastcall LoadItem(void* item, void*, void* buffer)
        {
            g_next(item, buffer);
            auto*& form = *reinterpret_cast<TESForm**>(static_cast<uint8_t*>(item) + addr::kItemChangeForm);
            using IsItemTypeFn = bool(__cdecl*)(uint32_t);
            if (!form || reinterpret_cast<IsItemTypeFn>(addr::kIsContainerItemType)(form->typeID))
                return;
            ++g_dropped;
            LOG_INFO("Saves: an inventory entry came back as %08X (form type %02X), which isn't an item; dropped (a "
                "temporary item's ID kept by the save)", form->refID, static_cast<unsigned>(form->typeID));
            form = nullptr;
        }
    }

    bool InstallLoadedItemGuard()
    {
        if (g_next)
            return true;
        const auto* code = reinterpret_cast<const uint8_t*>(addr::kInventoryLoadItems);
        long at = coop::FindOnlyCall(code, addr::kInventoryLoadItemsEnd - addr::kInventoryLoadItems,
            addr::kInventoryLoadItems, addr::kItemChangeLoadGame);
        if (at < 0)
        {
            LOG_WARN("Saves: the game's inventory loading isn't as expected; a save holding a temporary item's ID can "
                "crash on load (FalloutNV.exe+2D00B)");
            return false;
        }
        auto* p = const_cast<uint8_t*>(code) + at;
        DWORD old;
        if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
            return false;
        g_next = reinterpret_cast<LoadItemFn>(addr::kItemChangeLoadGame);
        int32_t ours = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&LoadItem) - (reinterpret_cast<uintptr_t>(p) + 5));
        std::memcpy(p + 1, &ours, 4);
        VirtualProtect(p, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 5);
        LOG_INFO("Saves: inventory entries that load as something other than an item are dropped (hooked the game's "
            "call at %08X)", static_cast<uint32_t>(addr::kInventoryLoadItems + at));
        return true;
    }

    uint32_t LoadedItemsDropped()
    {
        return g_dropped.load();
    }

    namespace
    {
        using ClearFormFn = void(__thiscall*)(void* saveLoad, TESForm* form);
        std::atomic<uint32_t> g_freedSkipped{0};
        uintptr_t g_rdataFrom = 0, g_rdataTo = 0;

        void FindReadOnlyData()
        {
            auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
                if (std::memcmp(section->Name, ".rdata", 6) == 0)
                {
                    g_rdataFrom = reinterpret_cast<uintptr_t>(base) + section->VirtualAddress;
                    g_rdataTo = g_rdataFrom + section->Misc.VirtualSize;
                }
        }

        // The class name the compiler left beside a table of functions (".?AVTESForm@@"), or "" where there is none
        const char* ClassOf(uintptr_t table)
        {
            __try
            {
                const char* type = *reinterpret_cast<const char* const*>(*reinterpret_cast<const uintptr_t*>(table - 4) + 12);
                return std::memcmp(type + 8, ".?A", 3) == 0 ? type + 8 : "";
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return "";
            }
        }

        // A live form's first word is its class's table of functions, in the game's read-only data. The game's own heap
        // overwrites that word when the form is freed. New Vegas Heap Replacer leaves freed memory as it was: there the
        // word is what the last destructor set, the table of a base class, which no live form has
        bool LooksAlive(const TESForm* form)
        {
            uintptr_t table = 0;
            __try
            {
                table = *reinterpret_cast<const uintptr_t*>(form);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (table < g_rdataFrom + 4 || table >= g_rdataTo || (table & 3) != 0)
                return false;
            const char* name = ClassOf(table);
            return std::strcmp(name, ".?AVTESForm@@") != 0 && std::strcmp(name, ".?AVBaseFormComponent@@") != 0;
        }

        // unlink the map's entry for id while it still points at this form (the entry itself is left to the heap)
        bool DropMapEntry(uint32_t id, const TESForm* form)
        {
            auto* map = *reinterpret_cast<NiTPointerMap<TESForm>**>(addr::kFormMap);
            if (!map || !map->m_numBuckets)
                return false;
            auto** link = &map->m_buckets[id % map->m_numBuckets];
            for (auto* entry = *link; entry; link = &entry->next, entry = entry->next)
                if (entry->key == id && entry->data == form)
                {
                    *link = entry->next;
                    if (map->m_numItems)
                        --map->m_numItems;
                    return true;
                }
            return false;
        }

        void __fastcall ClearFormChecked(void* saveLoad, void*, TESForm* form)
        {
            if (form && !LooksAlive(form))
            {
                uint32_t id = 0;
                __try
                {
                    id = form->refID;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                bool dropped = DropMapEntry(id, form);
                ++g_freedSkipped;
                LOG_WARN("Saves: the game's list of forms still held %08X after it was freed; left alone%s, the save's "
                    "own is made afresh", id, dropped ? " and its entry dropped" : "");
                return;
            }
            reinterpret_cast<ClearFormFn>(addr::kSaveLoadClearForm)(saveLoad, form);
        }

        bool GuardClearFormIn(uintptr_t from, uintptr_t to)
        {
            const auto* code = reinterpret_cast<const uint8_t*>(from);
            long at = coop::FindOnlyCall(code, to - from, from, addr::kSaveLoadClearForm);
            if (at < 0)
                return false;
            auto* p = const_cast<uint8_t*>(code) + at;
            DWORD old;
            if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
                return false;
            int32_t ours = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ClearFormChecked) -
                (reinterpret_cast<uintptr_t>(p) + 5));
            std::memcpy(p + 1, &ours, 4);
            VirtualProtect(p, 5, old, &old);
            FlushInstructionCache(GetCurrentProcess(), p, 5);
            return true;
        }
    }

    bool InstallFreedFormGuard()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        FindReadOnlyData();
        if (!g_rdataFrom)
            return false;
        bool load = GuardClearFormIn(addr::kSaveLoadLoadGame, addr::kSaveLoadLoadGameEnd);
        bool initial = GuardClearFormIn(addr::kSaveLoadCheckInitialData, addr::kSaveLoadCheckInitialDataEnd);
        s_done = load || initial;
        if (load && initial)
            LOG_INFO("Saves: a freed form the game still lists is left alone while loading (hooked 2 calls)");
        else
            LOG_WARN("Saves: the game's save loading isn't as expected (%s); a co-op character freed but still listed "
                "can crash a load (FalloutNV.exe+44A931)", load ? "its initial-data step" : initial ?
                "its main loop" : "both steps");
        return s_done;
    }

#ifdef NVCOOP_LAB
    std::string LabFreedForms()
    {
        InstallFreedFormGuard();
        std::string out = "freedforms";
        for (uint8_t type : {0x3A, 0x3B, 0x2A, 0x28})   // a reference, a character, an NPC's base, a weapon
        {
            auto* form = reinterpret_cast<TESForm*(__cdecl*)(uint8_t)>(addr::kCreateFormInstance)(type);
            if (!form)
                continue;
            const auto* word = reinterpret_cast<const uintptr_t*>(form);
            uintptr_t before = *word;
            bool live = LooksAlive(form);
            form->Destroy(true);
            uintptr_t after = *word;   // freed on purpose: this is what the guard has to go by
            char one[200];
            std::snprintf(one, sizeof(one), " ; type %02X before=%08X%s alive=%d after=%08X%s alive=%d", type,
                static_cast<uint32_t>(before), ClassOf(before), live, static_cast<uint32_t>(after),
                after >= g_rdataFrom + 4 && after < g_rdataTo ? ClassOf(after) : "", LooksAlive(form));
            out += one;
        }
        return out;
    }
#endif

    uint32_t FreedFormsSkipped()
    {
        return g_freedSkipped.load();
    }
}
