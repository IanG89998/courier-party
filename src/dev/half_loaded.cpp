// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "dev/half_loaded.h"

#ifdef NVCOOP_LAB

#include "game/addresses.h"
#include "game/hook_code.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"
#include "nvse/GameEffects.h"
#include "nvse/GameProcess.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <set>

namespace dev
{
    namespace
    {
        namespace addr = game::addr;
        constexpr uint32_t kToldAtMost = 40;
        constexpr int kMost = 64;

        using AttachModels = void(__thiscall*)(void* cell, bool);
        using LoadTempData = bool(__thiscall*)(void* cell);
        AttachModels g_attachModels = nullptr;
        LoadTempData g_loadTemp = nullptr;
        std::atomic<uint32_t> g_waiting{0}, g_used{0}, g_noInit{0}, g_effects{0}, g_targets{0}, g_npcs{0}, g_looks{0}, g_told{0};

        std::string Stack()
        {
            void* from[12] = {};
            const int n = CaptureStackBackTrace(2, 12, from, nullptr);
            std::string text;
            for (int i = 0; i < n; ++i)
            {
                char one[16];
                std::snprintf(one, sizeof(one), " %08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(from[i])));
                text += one;
            }
            return text;
        }

        struct Entry { uint32_t id, cell; bool actor; };

        // the forms between the two steps; -1 if the list can't be read (another thread is changing it)
        int Waiting(Entry* out)
        {
            __try
            {
                auto* save = *reinterpret_cast<uint8_t**>(addr::kSaveLoadSingleton);
                if (!save)
                    return 0;
                auto* const* buffers = *reinterpret_cast<uint8_t* const* const*>(save + addr::kSaveLoadBuffers);
                const uint32_t used = *reinterpret_cast<uint32_t*>(save + addr::kSaveLoadBufferCount);
                int n = 0;
                for (uint32_t i = 0; buffers && i < used && n < kMost; ++i)
                {
                    auto* form = buffers[i] ? *reinterpret_cast<TESForm* const*>(buffers[i] + addr::kLoadBufferForm) : nullptr;
                    if (!form)
                        continue;
                    const bool actor = form->typeID == kFormType_Character || form->typeID == kFormType_Creature;
                    const bool ref = actor || form->typeID == kFormType_TESObjectREFR;
                    TESObjectCELL* cell = ref ? static_cast<TESObjectREFR*>(form)->parentCell : nullptr;
                    out[n++] = {form->refID, cell ? cell->refID : 0, actor};
                }
                return n;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        std::string Text(const Entry* all, int n)
        {
            std::string text;
            for (int i = 0; i < n && i < 12; ++i)
            {
                char one[48];
                std::snprintf(one, sizeof(one), " %08X%s in %08X;", all[i].id, all[i].actor ? " (NPC)" : "", all[i].cell);
                text += one;
            }
            return text;
        }

        // bits 2 and 0x10: Load3D leaves the second step out
        uint32_t SaveFlags()
        {
            auto* save = *reinterpret_cast<uint8_t**>(addr::kSaveLoadSingleton);
            return save ? *reinterpret_cast<uint32_t*>(save + 0x244) : 0;
        }

        uint32_t IdOf(void* form) { return static_cast<TESForm*>(form)->refID; }
        int StateOf(void* cell) { return reinterpret_cast<int(__thiscall*)(void*)>(game::layout::kCellState)(cell); }
        bool HasNode(void* cell) { return reinterpret_cast<void*(__thiscall*)(void*)>(game::layout::kCellNode)(cell) != nullptr; }

        void __fastcall AttachModelsHook(void* cell, void*, bool now)
        {
            Entry all[kMost];
            if (int n = Waiting(all); n > 0)
            {
                ++g_used;
                if (++g_told <= kToldAtMost)
                    LOG_WARN("Half loaded: %d wait for the second step as the models of cell %08X are loaded:%s by%s", n,
                        IdOf(cell), Text(all, n).c_str(), Stack().c_str());
            }
            g_attachModels(cell, now);
        }

        bool __fastcall LoadTempHook(void* cell, void*)
        {
            Entry all[kMost];
            const int before = Waiting(all), state = StateOf(cell);
            const bool node = HasNode(cell);
            bool ok = g_loadTemp(cell);
            const int after = Waiting(all);
            if (node && after > before)   // Load3D runs the second step only for a cell without a node
            {
                ++g_noInit;
                if (++g_told <= kToldAtMost)
                    LOG_WARN("Half loaded: what is in cell %08X (state %d) is read while it has its 3D already: %d to %d wait "
                        "(save flags %X):%s by%s", IdOf(cell), state, before, after, SaveFlags(), Text(all, after).c_str(),
                        Stack().c_str());
            }
            return ok;
        }

        // a pointer that is still a form ID: the game's own forms are far above its program (0x400000 to 0x1400000)
        bool IsId(const void* p)
        {
            const auto v = reinterpret_cast<uint32_t>(p);
            return v && (v < 0x01400000 || v >= 0xFE000000);
        }

        // effects whose target isn't the NPC they are on, or whose caster is a form ID; packages and what they are aimed
        // at that are
        void LookAtNpcs()
        {
            static std::set<uint32_t> s_told;
            auto* manager = reinterpret_cast<const uint8_t*>(addr::kProcessManager);
            auto* objects = *reinterpret_cast<TESObjectREFR* const* const*>(manager + game::process::kManagerObjects);
            const uint32_t used = *reinterpret_cast<const uint16_t*>(manager + game::process::kManagerObjectCount);
            for (uint32_t i = 0; objects && i < used; ++i)
            {
                TESObjectREFR* ref = objects[i];
                if (!ref || (ref->typeID != kFormType_Character && ref->typeID != kFormType_Creature))
                    continue;
                ++g_npcs;
                auto* actor = static_cast<Actor*>(ref);
                const BaseProcess* process = actor->baseProcess;
                const void* aims[] = {process ? process->currentPackage.package : nullptr,
                    process ? process->currentPackage.targetRef : nullptr, reinterpret_cast<const void*>(actor->unk06C),
                    reinterpret_cast<const void*>(actor->unk070)};
                if (IsId(aims[0]) || IsId(aims[1]) || IsId(aims[2]) || IsId(aims[3]))
                {
                    ++g_targets;
                    if (s_told.insert(ref->refID).second && ++g_told <= kToldAtMost)
                        LOG_WARN("Half loaded: %08X in %08X has package %p for %p, and %p and %p: a form ID is no pointer",
                            ref->refID, ref->parentCell ? ref->parentCell->refID : 0, aims[0], aims[1], aims[2], aims[3]);
                }
                MagicTarget& target = actor->magicTarget;
                int guard = 0;
                EffectNode* effects = target.GetEffectList();
                for (auto* node = effects ? effects->Head() : nullptr; node && guard < 200; node = node->next, ++guard)
                {
                    ActiveEffect* effect = node->data;
                    if (!effect)
                        continue;
                    const uint32_t caster = reinterpret_cast<uint32_t>(effect->caster);
                    const bool casterIsId = IsId(effect->caster);
                    if (effect->target == &target && !casterIsId)
                        continue;
                    ++g_effects;
                    if (s_told.insert(ref->refID).second && ++g_told <= kToldAtMost)
                        LOG_WARN("Half loaded: %08X in %08X has an effect with target %p (its own is %p), caster %08X", ref->refID,
                            ref->parentCell ? ref->parentCell->refID : 0, effect->target, &target, caster);
                }
            }
        }
    }

    void CheckHalfLoaded(const char* when)
    {
        static std::set<uint32_t> s_before;
        const bool frame = std::strcmp(when, "frame") == 0;
        ++g_looks;
        Entry all[kMost];
        int n = Waiting(all);
        if (frame)
        {
            std::set<uint32_t> now;
            int stay = 0;
            for (int i = 0; i < n; ++i)
            {
                now.insert(all[i].id);
                if (s_before.count(all[i].id))
                    all[stay++] = all[i];
            }
            s_before.swap(now);
            n = stay;
            static DWORD s_last = 0;
            if (GetTickCount() - s_last > 500)
            {
                s_last = GetTickCount();
                LookAtNpcs();
            }
        }
        if (n <= 0)
            return;
        ++g_waiting;
        if (++g_told <= kToldAtMost)
            LOG_WARN("Half loaded: %d still wait for the second step (%s):%s", n, when, Text(all, n).c_str());
    }

    void WatchHalfLoaded()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        // push ebp; mov ebp, esp; then a push of -1, or room for locals of its own
        constexpr uint8_t kFrame[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        auto hook = [&](uintptr_t function, const void* to, auto& original)
        {
            const auto* p = reinterpret_cast<const uint8_t*>(function);
            uint8_t local[6];
            std::memcpy(local, p, sizeof(local));
            const bool room = local[0] == 0x55 && local[1] == 0x8B && local[2] == 0xEC && local[3] == 0x83 && local[4] == 0xEC;
            return game::HookStart(function, room ? local : kFrame, room ? 6 : 5, to, original);
        };
        const bool models = hook(game::layout::kCellAttachFinish, reinterpret_cast<const void*>(&AttachModelsHook), g_attachModels);
        const bool temp = hook(game::layout::kCellLoadRefs, reinterpret_cast<const void*>(&LoadTempHook), g_loadTemp);
        LOG_INFO("Half loaded: watching (models %d, references %d)", models, temp);
    }

    std::string HalfLoadedText()
    {
        return "halfloaded looks=" + std::to_string(g_looks) + " waiting=" + std::to_string(g_waiting) + " used=" +
            std::to_string(g_used) + " noinit=" + std::to_string(g_noInit) + " effects=" + std::to_string(g_effects) + " targets=" + std::to_string(g_targets) +
            " npcs=" + std::to_string(g_npcs);
    }
}

#endif
