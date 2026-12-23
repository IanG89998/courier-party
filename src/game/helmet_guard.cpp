// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/helmet_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstring>

// A helmet with a face loads as a task of its own (QueuedHelmet) and is put on the NPC when it is ready. By then the
// NPC's body can be empty: its model was unloaded as a player travelled away, or the helmet was taken off. The game
// (BipedAnim::AttachHelmet) then reads the number of the item in that slot through an empty pointer and crashes
// (FalloutNV.exe+44E3AA). A helmet whose slot is empty is no longer worn, so it isn't put on. This runs on the game's
// main thread and on its thread that copies models; there the slot can in theory still be emptied after the check.
// The body itself can be gone too, and its memory in use for something else, so that the slot only looks filled (the
// friend's crash of 2026-12-22). In one crash the game had cancelled the load before it freed the body, and put the helmet
// on all the same: for a whole model it asks whether the load was cancelled (QueuedReference::Attach), for a helmet it
// doesn't. In another the load was not cancelled, and the memory was another NPC's body by then. So a cancelled helmet is
// left out, a body that is freed no longer names its NPC, and a helmet goes only on a body of the NPC it was loaded for.
namespace game
{
    namespace
    {
        using AttachFn = void(__thiscall*)(void* body, void* faceModel, void* node, uint32_t slot);
        AttachFn g_attach = nullptr;   // the game's own
        using TaskFn = void(__thiscall*)(void* task);
        using FreeFn = void(__thiscall*)(void* body);
        TaskFn g_attachAll = nullptr;   // the game's own QueuedHelmet::Attach
        FreeFn g_free = nullptr;        // the game's own BipedAnim::~BipedAnim
        std::atomic<uint32_t> g_put{0}, g_late{0}, g_cancelled{0}, g_gone{0};
        thread_local const void* t_wearer = nullptr;   // the NPC the helmet being put on was loaded for

        constexpr uint32_t kTaskState = 0x0C, kTaskBody = 0x28, kTaskActor = 0x11C;
        constexpr int32_t kCancelled = 6;

        template <class T> T& Field(void* of, uint32_t offset)
        {
            return *reinterpret_cast<T*>(static_cast<uint8_t*>(of) + offset);
        }

        void Say(const char* why, uint32_t n)
        {
            if (n <= 5 || n % 1000 == 0)
                LOG_WARN("Models: a helmet finished loading after %s; not put on (the game could have crashed; %u so far)",
                    why, n);
        }
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false}, g_emptyNext{false}, g_cancelNext{false}, g_goneNext{false};
        std::atomic<uint32_t> g_freed{0};

        bool HasHelmet(void* task)
        {
            constexpr uint32_t kModels = 0xCC;
            for (uint32_t slot = 0; slot < 20; ++slot)
                if (Field<void*>(task, kModels + 4 * slot))
                    return true;
            return false;
        }
#endif

        void __fastcall AttachAll(void* task, void*)
        {
#ifdef NVCOOP_LAB
            // As in the crash dumps: the body's memory holds coordinates by now, and the load was cancelled or not
            struct Restore
            {
                void* task = nullptr;
                void* body = nullptr;
                int32_t state = 0;
                ~Restore() { if (task) { Field<void*>(task, kTaskBody) = body; Field<int32_t>(task, kTaskState) = state; } }
            } restore;
            static uint32_t s_coordinates[0x100];
            if (HasHelmet(task))
            {
                bool cancelled = g_cancelNext.exchange(false);
                if (cancelled || g_goneNext.exchange(false))
                {
                    for (uint32_t& word : s_coordinates)
                        word = 0x46E37506;
                    restore.task = task;
                    restore.body = Field<void*>(task, kTaskBody);
                    restore.state = Field<int32_t>(task, kTaskState);
                    Field<void*>(task, kTaskBody) = s_coordinates;
                    if (cancelled)
                        Field<int32_t>(task, kTaskState) = kCancelled;
                }
            }
            if (g_off)
                return g_attachAll(task);
#endif
            if (Field<int32_t>(task, kTaskState) == kCancelled)   // the cancel has already taken it off the game's list
                return Say("its load was cancelled", ++g_cancelled);
            const void* before = t_wearer;
            t_wearer = Field<void*>(task, kTaskActor);
            g_attachAll(task);
            t_wearer = before;
        }

        void __fastcall FreeBody(void* body, void*)
        {
            g_free(body);
#ifdef NVCOOP_LAB
            ++g_freed;
            if (g_off)
                return;
#endif
            Field<void*>(body, layout::kBodyActor) = nullptr;
        }

        void __fastcall Attach(void* body, void*, void* faceModel, void* node, uint32_t slot)
        {
            // before anything else of the body is read; without a name there's nothing to compare
#ifdef NVCOOP_LAB
            if (!g_off)
#endif
            if (t_wearer && Field<void*>(body, layout::kBodyActor) != t_wearer)
                return Say("its NPC's body was gone", ++g_gone);
            void** worn = reinterpret_cast<void**>(static_cast<char*>(body) + layout::kBodySlots +
                slot * layout::kBodySlotSize);
#ifdef NVCOOP_LAB
            struct Restore
            {
                void** at = nullptr;
                void* item = nullptr;
                ~Restore() { if (at) *at = item; }
            } restore;
            if (*worn && g_emptyNext.exchange(false))
            {
                restore.at = worn;
                restore.item = *worn;
                *worn = nullptr;
            }
            if (g_off)
                return g_attach(body, faceModel, node, slot);
#endif
            ++g_put;
            if (*worn)
                return g_attach(body, faceModel, node, slot);
            Say("its NPC's slot for it was emptied", ++g_late);
        }
    }

    void GuardLateHelmets()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        uintptr_t site = 0;   // the one call of AttachHelmet in QueuedHelmet::Attach
        int found = 0;
        for (uintptr_t at = addr::kQueuedHelmetAttach; at < addr::kQueuedHelmetAttach + 0x80; ++at)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(at) + 1, 4);
            if (*reinterpret_cast<const uint8_t*>(at) == 0xE8 && at + 5 + rel == addr::kAttachHelmet)
            {
                site = at;
                ++found;
            }
        }
        g_attach = reinterpret_cast<AttachFn>(addr::kAttachHelmet);
        if (found == 1 && HookCall(site, reinterpret_cast<const void*>(&Attach)))
        {
            constexpr uint8_t kAttachStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08};       // push ebp; mov ebp, esp; sub esp, 8
            constexpr uint8_t kFreeStart[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};   // ...; push ecx; mov [ebp-4], ecx
            HookStart(addr::kFreeBody, kFreeStart, sizeof(kFreeStart),
                reinterpret_cast<const void*>(&FreeBody), g_free);
            HookStart(addr::kQueuedHelmetAttach, kAttachStart, sizeof(kAttachStart),
                reinterpret_cast<const void*>(&AttachAll), g_attachAll);
            if (!g_free || !g_attachAll)
                LOG_WARN("Models: the game's code isn't as expected at %08X or %08X; a helmet that finishes loading after "
                    "its NPC's body is gone can still crash the game", static_cast<uint32_t>(addr::kFreeBody),
                    static_cast<uint32_t>(addr::kQueuedHelmetAttach));
            return LOG_INFO("Models: a helmet that finishes loading too late is left out instead of crashing (%08X)",
                static_cast<uint32_t>(site));
        }
        g_attach = nullptr;
        LOG_WARN("Models: the game's code at %08X isn't as expected (%d calls); left alone, so a helmet that finishes "
            "loading too late can still crash the game", static_cast<uint32_t>(addr::kQueuedHelmetAttach), found);
    }

#ifdef NVCOOP_LAB
    void LabHelmetGuard(bool on) { g_off = !on; }
    void LabNextHelmet(const std::string& what)
    {
        g_emptyNext = what == "empty";
        g_cancelNext = what == "cancelled";
        g_goneNext = what == "gone";
    }

    std::string LabHelmets()
    {
        return "helmetguard=" + std::to_string(g_attach && !g_off) + " put=" + std::to_string(g_put.load()) + " late=" +
            std::to_string(g_late.load()) + " cancelled=" + std::to_string(g_cancelled.load()) + " gone=" +
            std::to_string(g_gone.load()) + " freed=" + std::to_string(g_freed.load()) + " waiting=" +
            std::to_string(g_emptyNext || g_cancelNext || g_goneNext);
    }
#endif
}
