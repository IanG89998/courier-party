// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/physics_check.h"

#ifdef NVCOOP_LAB
#include "game/addresses.h"
#include "game/game.h"
#include "game/havok.h"
#include "game/internal.h"
#include "game/physics_list.h"
#include "game/heap_guard.h"
#include "game/physics_guard.h"
#include "game/sweep_check.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameProcess.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <set>
#endif

namespace game
{
#ifdef NVCOOP_LAB
    namespace
    {
        // Havok 7.1's hkLargeBlockAllocator, and the lock of the hkFreeListAllocator that owns it: from the stack of the
        // crash at +9D8245 and the decompiled 0x00DD8180, 0x00DD8010 and 0x00DD80D0
        constexpr uintptr_t kLock = 0x01204430, kHeap = 0x01204454;
        constexpr uint32_t kTreeMap = 0x08, kBins = 0x18;

        struct Free
        {
            uint32_t sizeBefore, head;   // head: the size; bit 0: the block before is in use, bit 1: this one is
            Free *next, *last, *child[2], *parent;
            uint32_t bin;
        };

        struct Look { uint32_t blocks = 0, bytes = 0, most = 0; char fault[220] = {}; };

        bool Fault(Look& look, const Free* at, const char* what)
        {
            const auto* w = reinterpret_cast<const uint32_t*>(at);
            snprintf(look.fault, sizeof(look.fault), "%s, block %p: %08X %08X %08X %08X %08X %08X %08X %08X", what,
                static_cast<const void*>(at), w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            return false;
        }

        bool One(Look& look, const Free* f)
        {
            uint32_t size = f->head & ~3u;
            if ((f->head & 3) != 1 || size < 0x100 || (size & 15))
                return Fault(look, f, "a free block's head is wrong");
            const auto* after = reinterpret_cast<const Free*>(reinterpret_cast<const char*>(f) + size);
            if (after->sizeBefore != size || (after->head & 1))
                return Fault(look, f, "the block after a free one doesn't know it is free");
            if (f->next->last != f || f->last->next != f)
                return Fault(look, f, "a free block's list is broken");
            ++look.blocks;
            look.bytes += size;
            look.most = size > look.most ? size : look.most;
            return true;
        }

        bool Under(Look& look, const Free* f, const void* parent, uint32_t bin, int depth)
        {
            if (depth > 64 || look.blocks > 200000)
                return Fault(look, f, "the free blocks go round in a circle");
            if (f->parent != parent || f->bin != bin)
                return Fault(look, f, "a free block isn't where the tree has it");
            if (!One(look, f))
                return false;
            for (const Free* same = f->next; same != f; same = same->next)
                if (look.blocks > 200000 || !One(look, same))
                    return look.fault[0] ? false : Fault(look, same, "a list of free blocks has no end");
            for (const Free* c : f->child)
                if (c && !Under(look, c, f, bin, depth + 1))
                    return false;
            return true;
        }

        bool All(Look& look)
        {
            uint32_t map = *reinterpret_cast<const uint32_t*>(kHeap + kTreeMap);
            for (uint32_t b = 0; b < 32; ++b)
                if (map & (1u << b))
                {
                    const auto* slot = reinterpret_cast<Free* const*>(kHeap + kBins) + b;
                    if (!*slot || !Under(look, *slot, slot, b, 0))
                        return false;
                }
            return true;
        }

        bool Guarded(Look& look)
        {
            auto* lock = reinterpret_cast<CRITICAL_SECTION*>(kLock);
            EnterCriticalSection(lock);
            bool ok = false;
            __try { ok = All(look); }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                snprintf(look.fault + strlen(look.fault), sizeof(look.fault) - strlen(look.fault), " (unreadable: a link "
                    "points nowhere, after %u good blocks)", look.blocks);
            }
            LeaveCriticalSection(lock);
            return ok;
        }

        bool g_damaged = false;
        const char* g_lastGood = "none";
        uint32_t g_lastGoodAt = 0, g_looks = 0;
        double g_ms = 0, g_mostMs = 0;
        Look g_look;

        // +0x08 of a bhkRefObject: Havok's object; +0x08 of an hkpWorldObject: its hkpWorld, null while in none
        void* HavokOf(const void* wrapper) { return wrapper ? *reinterpret_cast<void* const*>(static_cast<const char*>(wrapper) + 8) : nullptr; }

        struct Worlds { uint32_t right = 0, none = 0, wrong = 0, odd = 0; };

        void Bodies(char* object, void* world, Worlds& w, std::string& who, int depth)
        {
            if (!object || depth > 40)
                return;
            char* collision = *reinterpret_cast<char**>(object + 0x1C);
            if (void* body = collision ? HavokOf(*reinterpret_cast<char**>(collision + 0x10)) : nullptr)
            {
                void* in = HavokOf(body);
                ++(in == world ? w.right : in ? w.wrong : w.none);
                if (in && in != world && who.size() < 300)
                {
                    const char* name = *reinterpret_cast<const char* const*>(object + 0x08);
                    char one[100];
                    snprintf(one, sizeof(one), " %.40s in %p", name ? name : "?", in);
                    who += one;
                }
            }
            char* node = NiNodeOf(object);
            char* const* children = node ? *reinterpret_cast<char* const* const*>(node + layout::kNiNodeChildren) : nullptr;
            uint16_t slots = node ? *reinterpret_cast<const uint16_t*>(node + layout::kNiNodeChildSlots) : 0;
            for (uint16_t i = 0; children && i < slots; ++i)
                Bodies(children[i], world, w, who, depth + 1);
        }

        void TryBodies(char* object, void* world, Worlds& w, std::string& who)
        {
            __try { Bodies(object, world, w, who, 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) { ++w.odd; }
        }

        // the world a character's own shape is in (hkpCharacterProxy +0x30: its phantom)
        bool TryCharacter(TESObjectREFR* ref, void*& in)
        {
            __try
            {
                BaseProcess* process = static_cast<Actor*>(ref)->baseProcess;
                if (!process || process->processLevel > 1)
                    return false;
                void* proxy = HavokOf(static_cast<MiddleHighProcess*>(process)->charCtrl);
                void* phantom = proxy ? *reinterpret_cast<void**>(static_cast<char*>(proxy) + 0x30) : nullptr;
                if (!phantom)
                    return false;
                in = HavokOf(phantom);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }
    }

    void CheckHavokHeap(const char* step)
    {
        CheckFreedPhysics(step);
        if (g_damaged)
            return;
        LARGE_INTEGER from, to, rate;
        QueryPerformanceFrequency(&rate);
        QueryPerformanceCounter(&from);
        Look look;
        bool ok = Guarded(look);
        QueryPerformanceCounter(&to);
        double ms = (to.QuadPart - from.QuadPart) * 1000.0 / rate.QuadPart;
        ++g_looks;
        g_ms += ms;
        g_mostMs = ms > g_mostMs ? ms : g_mostMs;
        g_look = look;
        if (ok)
        {
            g_lastGood = step;
            g_lastGoodAt = GetTickCount();
            return;
        }
        g_damaged = true;
        LOG_ERROR("Havok's memory is damaged, found at \"%s\"; last good at \"%s\" %u ms ago: %s", step, g_lastGood,
            GetTickCount() - g_lastGoodAt, look.fault);
    }

    std::string HavokHeapText()
    {
        char out[420];
        snprintf(out, sizeof(out), "heap=%s heap_looks=%u heap_ms=%.3f heap_most_ms=%.2f heap_free=%u heap_blocks=%u",
            g_damaged ? "damaged" : g_looks ? "good" : "unknown", g_looks, g_looks ? g_ms / g_looks : 0.0, g_mostMs,
            g_look.bytes, g_look.blocks);
        return out + FreedPhysicsText() + FreedHeapText() + SweepText() + " " + LabPhysicsList();
    }

    std::string CheckPhysicsWorlds(void* physics, const std::vector<void*>& nodes, const std::vector<TESObjectREFR*>& actors)
    {
        static std::set<std::string> s_said;
        void* world = HavokOf(physics);
        Worlds bodies, characters;
        std::string who;
        for (void* node : nodes)
            TryBodies(static_cast<char*>(node), world, bodies, who);
        for (TESObjectREFR* a : actors)
        {
            void* in = nullptr;
            if (TryCharacter(a, in))
            {
                ++(in == world ? characters.right : in ? characters.wrong : characters.none);
                if (in && in != world)
                {
                    char one[80];
                    snprintf(one, sizeof(one), " character %08X in %p", RefId(a), in);
                    who += one;
                }
            }
            Worlds own;
            TryBodies(reinterpret_cast<char*>(a->GetNiNode()), world, own, who);
            bodies.right += own.right; bodies.none += own.none; bodies.wrong += own.wrong; bodies.odd += own.odd;
        }
        if (!who.empty() && s_said.size() < 40 && s_said.insert(who).second)
            LOG_WARN("Physics: in another physics world than the second world's (%p):%s", world, who.c_str());
        char out[200];
        snprintf(out, sizeof(out), "bodies=%u bodies_none=%u bodies_wrong=%u bodies_odd=%u chars=%u chars_none=%u chars_wrong=%u",
            bodies.right, bodies.none, bodies.wrong, bodies.odd, characters.right, characters.none, characters.wrong);
        return out;
    }
#else
    void CheckHavokHeap(const char*) {}
    std::string HavokHeapText() { return ""; }
    std::string CheckPhysicsWorlds(void*, const std::vector<void*>&, const std::vector<TESObjectREFR*>&) { return ""; }
#endif
}
