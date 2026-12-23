// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/disguise.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "game/locks.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace game
{
    namespace
    {
        constexpr size_t kMaxDisguised = 8;
        // written by the game's main thread, read by its AI threads too
        std::atomic<TESObjectREFR*> g_who[kMaxDisguised] = {};
        std::atomic<uint32_t> g_as[kMaxDisguised] = {};
        constexpr size_t kMaxSeenThrough = 64;
        std::atomic<uint32_t> g_seenThrough[kMaxDisguised][kMaxSeenThrough] = {};   // up to the first 0
        std::atomic<bool> g_any{false};
        std::atomic<bool> g_brotherhoodJoined{false}, g_khansJoined{false};
        bool g_installed = false;

        constexpr uint32_t kNobody = 0xFFFFFFFF;
        thread_local uint32_t t_disguise = kNobody;   // of the friend's character the game is judging on this thread

        thread_local bool t_seenThrough = false;      // by the one it is judged with

        using PairFn = int(__cdecl*)(int, TESForm*, TESForm*);

        int __cdecl PairHook(int soFar, TESForm* a, TESForm* b)
        {
            auto original = reinterpret_cast<PairFn>(addr::kCombineFightReaction);
            if (t_disguise == kNobody || !a || !b)
                return original(soFar, a, b);
            return coop::DisguisedPair(soFar, a->refID, b->refID, t_disguise, t_seenThrough, [&](int so, uint32_t x, uint32_t y)
            {
                TESForm* fx = x == a->refID ? a : x == b->refID ? b : LookupForm(x);
                TESForm* fy = y == b->refID ? b : y == a->refID ? a : LookupForm(y);
                return fx && fy && fx->typeID == kFormType_TESFaction && fy->typeID == kFormType_TESFaction ?
                    original(so, fx, fy) : so;
            });
        }

        int __fastcall ReactionHook(TESObjectREFR* self, void*, TESObjectREFR* other, bool* fromCrime)
        {
            uint32_t before = t_disguise;
            bool seenBefore = t_seenThrough;
            t_disguise = kNobody;
            t_seenThrough = false;
            if (g_any.load(std::memory_order_acquire))
                for (size_t i = 0; i < kMaxDisguised; ++i)
                {
                    TESObjectREFR* who = g_who[i].load(std::memory_order_relaxed);
                    if (who && (who == self || who == other))
                    {
                        t_disguise = g_as[i].load(std::memory_order_relaxed);
                        if (TESObjectREFR* npc = who == self ? other : self)
                            for (const auto& seen : g_seenThrough[i])
                            {
                                uint32_t id = seen.load(std::memory_order_relaxed);
                                if (!id)
                                    break;
                                t_seenThrough |= id == npc->refID;
                            }
                        break;
                    }
                }
            int reaction = reinterpret_cast<int(__thiscall*)(TESObjectREFR*, TESObjectREFR*, bool*)>(
                addr::kFactionFightReaction)(self, other, fromCrime);
            t_disguise = before;
            t_seenThrough = seenBefore;
            return reaction;
        }

        // every direct call to target in the game's code
        std::vector<uintptr_t> CallsTo(uintptr_t target)
        {
            std::vector<uintptr_t> sites;
            auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base +
                reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
            uintptr_t at = base + s->VirtualAddress, end = at + s->Misc.VirtualSize;
            if (target < at || target >= end)
                return sites;
            for (; at + 5 <= end; ++at)
            {
                const auto* p = reinterpret_cast<const uint8_t*>(at);
                if (*p != 0xE8)
                    continue;
                int32_t rel;
                std::memcpy(&rel, p + 1, 4);
                if (at + 5 + rel == target)
                    sites.push_back(at);
            }
            return sites;
        }

        bool GlobalIsOne(uint32_t id)
        {
            TESForm* form = LookupForm(id);
            return form && form->typeID == kFormType_TESGlobal && static_cast<TESGlobal*>(form)->data == 1.0f;
        }

        double Variable(const std::vector<std::pair<uint32_t, double>>& vars, uint32_t id)
        {
            for (const auto& [var, value] : vars)
                if (var == id)
                    return value;
            return 0;
        }
    }

    bool InstallDisguises()
    {
        if (g_installed)
            return true;
        std::vector<uintptr_t> pairs = CallsTo(addr::kCombineFightReaction);
        std::vector<uintptr_t> reactions = CallsTo(addr::kFactionFightReaction);
        if (pairs.size() != addr::kCombineFightReactionCalls || reactions.empty())
        {
            LOG_WARN("Disguises: the game's faction check isn't as expected (%zu and %zu calls); the host's faction "
                "armour covers everyone", pairs.size(), reactions.size());
            return false;
        }
        for (uintptr_t site : pairs)
            HookCall(site, reinterpret_cast<const void*>(&PairHook));
        for (uintptr_t site : reactions)
            HookCall(site, reinterpret_cast<const void*>(&ReactionHook));
        g_installed = true;
        LOG_INFO("Disguises: each player's own (the game's faction check hooked at %zu places)", reactions.size());
        return true;
    }

    bool OnTheirSide(TESObjectREFR* npc, TESObjectREFR* who)
    {
        bool fromCrime = false;
        return npc && who && ReactionHook(npc, nullptr, who, &fromCrime) >= 2;   // 2 ally, 3 friend
    }

    uint32_t DisguiseOf(const std::vector<uint32_t>& worn)
    {
        return coop::DisguiseOf(worn, [](uint32_t item) -> uint32_t
        {
            TESForm* form = LookupForm(item);
            if (!form || form->typeID != kFormType_TESObjectARMO)
                return 0;
            const Script* script = static_cast<TESObjectARMO*>(form)->scriptable.script;
            return script ? script->refID : 0;
        });
    }

    void SetDisguises(const Disguised* of, size_t count)
    {
        count = g_installed ? (std::min)(count, kMaxDisguised) : 0;
        if (!count && !g_any.load(std::memory_order_relaxed))
            return;
        bool brotherhood = count && GlobalIsOne(ids::kStoryBrotherhood), khans = count && GlobalIsOne(ids::kStoryKhans);
        for (size_t i = 0; i < kMaxDisguised; ++i)
        {
            g_as[i].store(i < count ? coop::WithTruces(of[i].disguise, brotherhood, khans) : 0, std::memory_order_relaxed);
            size_t seen = i < count && of[i].seenThrough ? (std::min)(of[i].seenThrough->size(), kMaxSeenThrough) : 0;
            for (size_t n = 0; n < kMaxSeenThrough; ++n)
                g_seenThrough[i][n].store(n < seen ? (*of[i].seenThrough)[n] : 0, std::memory_order_relaxed);
            g_who[i].store(i < count ? of[i].ref : nullptr, std::memory_order_relaxed);
        }
        g_any.store(count != 0, std::memory_order_release);
    }

    std::vector<uint32_t> NewlySeenThrough(TESObjectREFR* who, const std::vector<uint32_t>& already)
    {
        std::vector<uint32_t> out;
        coop::Pose at, them;
        if (!g_installed || !GetPose(who, at))
            return out;
        static std::vector<TESObjectREFR*> s_near;
        NearbyActors(s_near);
        for (TESObjectREFR* npc : s_near)
        {
            if (npc == who || std::find(already.begin(), already.end(), npc->refID) != already.end() ||
                already.size() + out.size() >= kMaxSeenThrough || IsDead(npc) || !GetPose(npc, them) ||
                them.space != at.space || std::hypot(them.x - at.x, them.y - at.y, them.z - at.z) > coop::kSeeThroughDistance)
                continue;
            for (auto [faction, rank] : Factions(npc))
                if (rank >= 0 && coop::SeesThroughDisguises(faction))
                {
                    out.push_back(npc->refID);
                    break;
                }
        }
        return out;
    }

    std::vector<uint32_t> Alarmed(TESObjectREFR* who, uint32_t disguise, const std::vector<uint32_t>& seenThrough,
        uint32_t& alarmed)
    {
        std::vector<uint32_t> out;
        if (!g_installed)
            return out;
        for (const coop::DisguiseKind& k : coop::kDisguises)
        {
            if (!(disguise & k.bit))
                continue;
            for (size_t i = 0; i < seenThrough.size() && !(alarmed & k.bit); ++i)
            {
                TESObjectREFR* npc = LookupRef(seenThrough[i]);
                if (!npc || !IsActor(npc) || IsDead(npc))
                    continue;
                auto factions = Factions(npc);
                auto sniffer = factions.find(k.sniffers);
                if (sniffer != factions.end() && sniffer->second >= 0 && CombatTarget(npc) == RefId(who))
                    alarmed |= k.bit;
            }
            if (!(alarmed & k.bit))
                continue;
            for (TESObjectREFR* npc : OwnerWitnesses(LookupForm(k.fooled), who))
                if (std::find(seenThrough.begin(), seenThrough.end(), npc->refID) == seenThrough.end() &&
                    std::find(out.begin(), out.end(), npc->refID) == out.end() &&
                    seenThrough.size() + out.size() < kMaxSeenThrough)
                    out.push_back(npc->refID);
        }
        return out;
    }

    std::vector<ReputationInfo> ReadTrueReputations()
    {
        std::vector<ReputationInfo> reps = ReadReputations();
        auto vars = QuestVariables(coop::kDisguiseQuest);
        if (Variable(vars, coop::kDisguiseWornVar) == 0)
            return reps;
        for (ReputationInfo& r : reps)
            for (const coop::KeptReputation& k : coop::kKeptReputations)
                if (r.form == k.reputation)
                {
                    r.fame += static_cast<float>(Variable(vars, k.fameVar));
                    r.infamy += static_cast<float>(Variable(vars, k.infamyVar));
                }
        return reps;
    }

    bool ReputationHidden(uint32_t reputation)
    {
        bool kept = reputation == coop::kWhiteGloveReputation;
        for (const coop::KeptReputation& k : coop::kKeptReputations)
            kept = kept || k.reputation == reputation;
        if (!kept)
            return false;
        uint32_t mine = DisguiseOf(PlayerGear());
        return mine && (reputation != coop::kWhiteGloveReputation || (mine & coop::kDisguiseWhiteGlove)) &&
            Variable(QuestVariables(coop::kDisguiseQuest), coop::kDisguiseWornVar) != 0;
    }
}
