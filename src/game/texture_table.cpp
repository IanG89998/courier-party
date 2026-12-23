// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/texture_table.h"

#include "coop/call_scan.h"
#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

// The game keeps its loaded textures in seven maps by size (BSTexturePalette), and one more map from a texture's file to
// its entry in those. SetTexture looks for a texture by its name, in the map of its size only, so one file can get a
// second entry: in Dead Money's villa the older entry's texture had no name (seen 2026-12-22). The file map then lists
// both under the same file. When one of the two is let go, BSEntryMap::Remove takes out the first one listed for that
// file, whichever it is. That is the newer one, so when the older one goes, the file map keeps an entry that has been
// freed. The next search for a file in that place reads it: for a while that goes unnoticed, and once the game has given
// the memory back it crashes (+661A74).
// So a file is taken off the list before it is listed again. The game found the newest entry before, and still does; the
// older one stays in the map of its size, and no longer has a file to take off the list when it goes.
namespace game
{
    namespace
    {
        using Remove = void*(__thiscall*)(void* map, void* file);
        using SetAt = void(__thiscall*)(void* map, void* file, void* item);

        std::atomic<uint32_t> g_again{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        bool g_hooked = false;

        // an entry's texture: its file's path (NiTexture::GetPath) and its size
        void Name(const char* what, void* item)
        {
            auto* texture = *static_cast<void***>(item);
            auto** calls = static_cast<void**>(*texture);
            using SizeFn = uint32_t(__thiscall*)(void*);
            using PathFn = const char* const*(__thiscall*)(void*);
            const char* const* path = reinterpret_cast<PathFn>(calls[39])(texture);
            LOG_INFO("Textures: %s: %.200s, %ux%u", what, path && *path ? *path : "?",
                reinterpret_cast<SizeFn>(calls[37])(texture), reinterpret_cast<SizeFn>(calls[38])(texture));
        }
#endif

        // the game holds the table's lock here
        void __fastcall ListFile(void* map, void*, void* file, void* item)
        {
#ifdef NVCOOP_LAB
            if (g_off)
                return reinterpret_cast<SetAt>(addr::kTextureFilesSetAt)(map, file, item);
#endif
            for (void* was; (was = reinterpret_cast<Remove>(addr::kTextureFilesRemove)(map, file)) != nullptr;)
            {
                ++g_again;
#ifdef NVCOOP_LAB
                Name("listed before", was);
                Name("listed now", item);
#endif
            }
            reinterpret_cast<SetAt>(addr::kTextureFilesSetAt)(map, file, item);
        }
    }

    void FixTextureTable()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        long at = coop::FindOnlyCall(reinterpret_cast<const uint8_t*>(addr::kSetTexture),
            addr::kSetTextureEnd - addr::kSetTexture, addr::kSetTexture, addr::kTextureFilesSetAt);
        if (at < 0 || !HookCall(addr::kSetTexture + at, reinterpret_cast<const void*>(&ListFile)))
            return LOG_WARN("Textures: the game's code isn't as expected at %08X; left alone, so a texture file loaded "
                "twice can still crash the game", static_cast<uint32_t>(addr::kSetTexture));
#ifdef NVCOOP_LAB
        g_hooked = true;
#endif
        LOG_INFO("Textures: a file loaded twice is listed once (%08X)", static_cast<uint32_t>(addr::kSetTexture + at));
    }

#ifdef NVCOOP_LAB
    void LabTextureTable(bool fixed) { g_off = !fixed; }

    namespace
    {
        constexpr uint32_t kSizes = 7, kSizeMap = 0xB28, kSizeBuckets = 713, kFileBuckets = 1001;

        struct Listed
        {
            void* texture;
            void* file;
            Listed* next;
        };

        struct Node
        {
            Listed* item;
            Node* next;
        };

        struct Counts
        {
            uint32_t items = 0, listed = 0, twice = 0, left = 0;
        };

        // an entry that is in none of the seven maps has been freed: only its address is looked at
        Counts Count(uint8_t* sizes, Node** files, std::vector<Listed*>& items, std::vector<void*>& seen)
        {
            Counts c;
            for (uint32_t m = 0; m < kSizes; ++m)
                for (uint32_t b = 0; b < kSizeBuckets; ++b)
                    for (Listed* i = reinterpret_cast<Listed**>(sizes + m * kSizeMap)[b]; i; i = i->next)
                        items.push_back(i);
            std::sort(items.begin(), items.end());
            for (uint32_t b = 0; b < kFileBuckets; ++b)
                for (Node* n = files[b]; n; n = n->next)
                {
                    ++c.listed;
                    if (!std::binary_search(items.begin(), items.end(), n->item))
                        ++c.left;
                    else
                        seen.push_back(n->item->file);
                }
            std::sort(seen.begin(), seen.end());
            for (size_t i = 1; i < seen.size(); ++i)
                c.twice += seen[i] == seen[i - 1];
            c.items = static_cast<uint32_t>(items.size());
            return c;
        }
    }

    std::string LabTextureTableText()
    {
        auto* sizes = *reinterpret_cast<uint8_t**>(addr::kTextureSizes);
        auto** files = *reinterpret_cast<Node***>(addr::kTextureFiles);
        if (!sizes || !files)
            return "no texture table";
        std::vector<Listed*> items;
        std::vector<void*> seen;
        items.reserve(65536);   // nothing is allocated while the lock is held
        seen.reserve(65536);
        // BSSpinLock: the thread that has it, and how often
        auto* owner = reinterpret_cast<volatile LONG*>(addr::kTextureLock);
        auto* depth = reinterpret_cast<volatile LONG*>(addr::kTextureLock + 4);
        LONG us = static_cast<LONG>(GetCurrentThreadId());
        if (*owner == us)
            return "the texture table is in use by us";
        while (InterlockedCompareExchange(owner, us, 0) != 0)
            Sleep(0);
        *depth = 1;
        Counts c = Count(sizes, files, items, seen);
        *depth = 0;
        InterlockedExchange(owner, 0);
        return "texturetable=" + std::to_string(g_hooked && !g_off ? 1 : 0) + " textures=" + std::to_string(c.items) +
            " listed=" + std::to_string(c.listed) + " twice=" + std::to_string(c.twice) + " left=" +
            std::to_string(c.left) + " again=" + std::to_string(g_again.load());
    }
#endif
}
