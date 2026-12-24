// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/list_shrink_guard.h"

#include "coop/list_shrink.h"
#include "game/hook_code.h"
#include "log.h"

#include <atomic>
#include <cstdint>
#include <vector>

// When an entry is taken out of one of the game's lists, the list may get a smaller buffer. The question whether it may
// is answered wrongly for lists with room for more than 1,024 entries, and the copying then writes past the new buffer,
// over whatever lies there. Seen 2026-12-24: the host's list of trees that wait until their distant pictures can be
// hidden, as a cell was unloaded. The host crashed later, in the lights or elsewhere. All twelve places that shrink a list
// ask the one function that is answered here, and otherwise just move the entries up in the buffer they have.
namespace game
{
    namespace
    {
        constexpr uintptr_t kMayShrink = 0x006F3170;
        constexpr uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};

        struct List   // BSSimpleArray
        {
            const void* const* table;
            uint32_t* items;
            uint32_t size;
            uint32_t capacity;
        };
        using MayShrinkFn = bool(__thiscall*)(const List*);

        MayShrinkFn g_original = nullptr;
        std::atomic<uint32_t> g_refused{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false}, g_checking{false};
        std::atomic<uint32_t> g_trees{0}, g_longest{0};
        bool Off() { return g_off; }

        // the trees that wait, of the terrain that is shown now (BGSTerrainManager)
        const List* Trees()
        {
            const char* terrain = *reinterpret_cast<char* const*>(0x011D8670);
            return terrain ? reinterpret_cast<const List*>(terrain + 0x2C) : nullptr;
        }
#else
        bool Off() { return false; }
#endif

        bool __fastcall MayShrink(const List* list)
        {
            if (Off() || coop::ListMayShrink(list->size, list->capacity))
                return coop::GameShrinksList(list->size, list->capacity);
            if (!coop::GameShrinksList(list->size, list->capacity))
                return false;
#ifdef NVCOOP_LAB
            if (g_checking)
                return false;
            g_trees += list == Trees();
            if (list->size > g_longest)
                g_longest = list->size;
#endif
            if (++g_refused == 1)
                LOG_INFO("Lists: one with %u entries and room for %u keeps its buffer; the game would have written past "
                    "a smaller one", list->size, list->capacity);
            return false;
        }
    }

    void GuardListShrink()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        if (HookStart(kMayShrink, kStart, sizeof(kStart), reinterpret_cast<const void*>(&MayShrink), g_original))
            LOG_INFO("Lists: a long one only gets a smaller buffer when everything fits");
        else
            LOG_WARN("Lists: the game's code that makes a list smaller isn't as expected, so a long one can still crash it");
    }

#ifdef NVCOOP_LAB
    void LabShrinkGuard(bool on) { g_off = !on; }

    std::string LabLists()
    {
        const List* trees = Trees();
        return "shrinkguard=" + std::to_string(g_original && !g_off) + " refused=" + std::to_string(g_refused.load()) +
            " trees=" + std::to_string(g_trees.load()) + " longest=" + std::to_string(g_longest.load()) + " waiting=" +
            std::to_string(trees ? trees->size : 0) + " room=" + std::to_string(trees ? trees->capacity : 0);
    }

    namespace
    {
        constexpr uint32_t kSpace = 0x4000, kUntouched = 0xC0DEC0DE;   // entries every buffer really has
        std::vector<std::vector<uint32_t>> g_buffers;

        uint32_t* __fastcall Allocate(List*, void*, uint32_t)
        {
            g_buffers.emplace_back(kSpace, kUntouched);
            return g_buffers.back().data();
        }
        void __fastcall Deallocate(List*, void*, uint32_t*) {}   // they all go at the end
        const void* const kTable[] = {nullptr, reinterpret_cast<const void*>(&Allocate),
            reinterpret_cast<const void*>(&Deallocate), nullptr};

        struct Case { uint32_t capacity, size, at, count; };   // count 0: the removal of one; else of so many
    }

    std::string LabListCheck()
    {
        constexpr Case kCases[] = {{1220, 700, 5, 0}, {1220, 700, 699, 0}, {1500, 1400, 1399, 0}, {2047, 900, 0, 0},
            {1220, 200, 150, 0}, {4096, 2000, 1999, 0}, {4096, 100, 50, 0}, {1024, 256, 255, 0}, {8, 2, 1, 0},
            {1220, 700, 600, 3}, {1220, 100, 60, 3}, {1024, 200, 100, 10}};
        int past = 0, wrong = 0, shrunk = 0;
        g_checking = true;
        for (const Case& c : kCases)
        {
            g_buffers.clear();
            List list{kTable, nullptr, c.size, c.capacity};
            list.items = Allocate(&list, nullptr, c.capacity);
            for (uint32_t i = 0; i < c.capacity; ++i)   // what is behind the list's end is left from before
                list.items[i] = i + 1;
            const uint32_t count = c.count ? c.count : 1;
            if (c.count)
                reinterpret_cast<void(__thiscall*)(List*, uint32_t, uint32_t, bool)>(0x0098EBE0)(&list, c.at, count, true);
            else
                reinterpret_cast<void(__thiscall*)(List*, uint32_t, bool)>(0x006BF8F0)(&list, c.at, true);
            shrunk += list.capacity < c.capacity;
            bool beyond = false, off = list.size != c.size - count;
            for (uint32_t i = list.capacity; i < kSpace; ++i)
                beyond |= list.items[i] != kUntouched;
            for (uint32_t i = 0; i < list.size; ++i)
                off |= list.items[i] != (i < c.at ? i + 1 : i + 1 + count);
            past += beyond;
            wrong += off;
        }
        g_checking = false;
        g_buffers.clear();
        return "lists=" + std::to_string(std::size(kCases)) + " past=" + std::to_string(past) + " wrong=" +
            std::to_string(wrong) + " shrunk=" + std::to_string(shrunk) + " " + LabLists();
    }
#endif
}
