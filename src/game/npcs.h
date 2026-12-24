// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/copy_kill.h"
#include "coop/copy_revive.h"

#include "coop/coop.h"
#include "coop/given_rounds.h"
#include "coop/holds.h"
#include "coop/kept_off.h"
#include "coop/shot_counter.h"
#include "game/body_sync.h"
#include "game/game.h"
#include "game/puppet.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

class TESObjectREFR;

namespace game
{
    class StandIns;

    class Npcs
    {
    public:
        void Share(coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns);
        void Update(coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns);
        void Attack(uint32_t ref, uint8_t shots, bool reload, bool release = false);
        void CheckDesyncs(coop::Coop& coop, uint32_t now, const coop::Pose& myPose);
        // friends: the host's NPCs near us that ours doesn't show, and why
        const std::map<uint32_t, const char*>& NotHere() const { return m_notHere; }
        bool IsHeld(uint32_t ref) const { return m_holds.IsHeld(ref); }
        struct HeldRow { uint32_t ref = 0; bool hidden = false; std::string answer; };
        std::vector<HeldRow> HeldNow() const;
        void ReleaseAll();
        void Forget();
        std::vector<uint32_t> MadeRefIds() const;
        static void LabOldWay(bool old) { s_labOld = old; }   // no copies of missing NPCs, held ones never switched off
        static void LabNotHere(uint32_t ref) { s_labNotHere = ref; }   // the host answers as if its game didn't have this one
        static void LabKeepOnlyHere(bool on) { s_labKeepOnlyHere = on; }   // ones the host's game doesn't have stay, held
        // Copies of ours the game unloaded, by our reference: a save keeps them, so the save notes them too
        struct Lost { uint32_t base = 0, roll = 0; bool told = false; };
        std::map<uint32_t, Lost> LostCopies() const { return s_labLoseCopies ? std::map<uint32_t, Lost>{} : m_lost; }
        void KnowLost(const std::map<uint32_t, Lost>& saved);
        void ParkLost();
        void CleanLeftovers(const coop::Coop& coop, uint32_t now, const StandIns& standIns);   // alone, or as the host
        static void LabUseDoor(uint32_t door) { s_labDoor = door; }   // each new copy's AI goes to use this door
        static void LabLoseCopies(bool on) { s_labLoseCopies = on; }   // copies made where nothing is loaded, as before
        static void LabLeaveHidden(bool on) { s_labLeaveHidden = on; }   // ones switched off elsewhere never follow the host's
        static void LabCopySteps(uint32_t steps) { s_labSteps = steps; }
        uint32_t HostRefOf(uint32_t ourRef) const;
        TESObjectREFR* OurRefOf(uint32_t hostRef) const { return Find(hostRef); }
        // friends: our NPC or copy is one the host's game runs and we copy
        bool CopiedFromHost(uint32_t ourRef) const;
        // our own NPC, switched off because the host's game rolled a different one: a copy stands in for it
        bool SwitchedOffForCopy(uint32_t ourRef) const { return m_rerolled.count(ourRef) != 0; }
        TESObjectREFR* BodyOf(uint32_t hostRef, uint32_t now) const;
        void UpdateBodies(coop::Coop& coop, const coop::Pose& me, uint32_t now) { m_bodies.Update(coop, *this, me, now); }
        const BodySync& Bodies() const { return m_bodies; }
        // host: a friend's game has a copy of this living NPC of ours
        bool SharesLiving(uint32_t ref) const;
        // friends: our copy of a living NPC whose items we're looking at holds only what the host's does (no weapon or
        // rounds of ours) and is left as it is until StopTrading
        void StartTrading(uint32_t ourRef);
        void StopTrading() { m_trading = 0; }

    private:
        struct Entry
        {
            Puppet puppet;
            uint32_t nextBringAt = 0;
            float hostHealth = -1;
            float ownMaxHealth = 0;
            uint32_t nextHealthCheck = 0;
            uint32_t healthOffSince = 0;
            uint32_t healthSetAt = 0;
            uint32_t no3DSince = 0;
            uint32_t idle = 0;
            uint32_t weapon = 0;
            uint32_t gaveWeapon = 0;
            uint32_t nextWeaponCheck = 0;
            uint32_t weaponGifts = 0;
            uint32_t allGifts = 0;
            coop::GivenRounds rounds;
            uint32_t nextSitCheck = 0;
            uint32_t sittingSince = 0;
            uint32_t gearChanges = 0;
            uint32_t nextGearCheck = 0;
            uint32_t dressings = 0;
        };
        void UpdateCopies(const coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns);
        static bool LoadedPlace(const coop::Pose& at, const coop::Pose& myPose);
        static bool InLoadedPlace(TESObjectREFR* ours, const coop::Pose& myPose);
        bool IsLeftover(TESObjectREFR* actor, const coop::Coop& coop, const StandIns& standIns) const;
        void SwitchOffLeftovers(const std::vector<TESObjectREFR*>& leftovers);
        void HoldUnshared(coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns);
        void AskWhereHeldAre(coop::Coop& coop, uint32_t now, const coop::Pose& myPose);
        std::map<uint32_t, uint32_t> m_spotAskedAt;
        static constexpr uint32_t kSpotAskEveryMs = 10000;
        void LetGoOfHold(const coop::Holds::Released& held, bool nowOurCopy);
        void ReleaseHolds();
        void ShowHidden(coop::Coop& coop, const coop::Pose& myPose);
        void ShowAgain(uint32_t ref, const char* why);
        void HideAway(uint32_t ref, TESObjectREFR* actor, const coop::Pose& there);
        std::set<uint32_t> m_hidden;   // held, then switched off by us: off, dead or out of our view in the host's game
        coop::HostSide HostSideOf(uint32_t localRef, const coop::Coop& coop) const;
        struct Held
        {
            Puppet puppet;
            coop::Pose spot;
            std::string answer;   // what the host's game last said about it
            bool hereRun = false; // and whether it runs the place ours stands in: then only we see ours
        };
        coop::Holds m_holds;
        std::map<uint32_t, Held> m_heldActors;
        uint32_t m_nextHoldLook = 0, m_holdsStarted = 0;
        TESObjectREFR* Find(uint32_t ref) const;
        TESObjectREFR* Make(uint32_t ref, const coop::RemoteNpc& npc, const coop::Pose& pose, uint32_t now);
        void Unmake(uint32_t ref);
        void Release(uint32_t ref);
        struct TakeBack
        {
            uint32_t ourRef = 0;
            uint32_t weapon = 0;
            coop::GivenRounds rounds;
        };
        void TakeBackGifts(TESObjectREFR* actor, TakeBack& gifts);
        void TakeBackWhenClosed();
        std::vector<TakeBack> m_takeBacks;
        uint32_t m_trading = 0;   // ours
        void LogStats(uint32_t now, size_t shared);
        uint32_t m_nextDesyncCheck = 0, m_nextDesyncLog = 0, m_desyncLooks = 0, m_desyncSeen = 0;

        std::map<uint32_t, Entry> m_entries;
        std::vector<TESObjectREFR*> m_nearby;
        struct Watched
        {
            int action = -1;
            GunState gun;
            coop::ShotCounter shotCounter;
            uint32_t nextGearAt = 0;
            uint32_t nextGunCheck = 0;
            bool isGun = false;
            bool weaponWasOut = false;
            uint16_t limbs = 0;
            uint32_t nextLimbCheck = 0;
            uint32_t diedAt = 0;
            uint32_t nextLootAt = 0;
            uint8_t pile = 0;
            net::NpcState last;
            uint32_t lastSpace = 0;
            uint32_t leftAt = 0;
            bool leftSaid = false;
        };
        static constexpr uint32_t kLeftWordMs = 2000;
        struct HostSpot
        {
            coop::Pose pose;
            uint32_t at = 0;
        };
        std::map<uint32_t, HostSpot> m_lastHostSpot;
        static constexpr uint32_t kHostSpotMs = 10000;
        void AnswerSpotAsks(coop::Coop& coop);
        std::map<uint32_t, std::string> m_spotSaid;   // host: what we last answered about each NPC a friend holds
        struct Made
        {
            uint32_t localId = 0;
            uint32_t loadedAt = 0;
            uint32_t from = 0, ourBase = 0;
            uint32_t hostBase = 0, hostRoll = 0;   // what the host's NPC was when ours was made
#ifdef NVCOOP_LAB
            int usedDoor = 0;
#endif
        };
        std::map<uint32_t, Made> m_made;
        uint32_t m_leftovers = 0;
        bool m_heapSeen = false;
        std::map<uint32_t, Lost> m_lost;            // copies of ours the game unloaded: they come back with their place
        std::map<uint32_t, uint32_t> m_remakeAt;    // by the host's NPC: when its copy was last lost, or may be made again
        std::map<uint32_t, const char*> m_notHere;
        // Ours that are off because a copy stands for them, and since when nothing speaks against switching them on
        // (0: something does). They wait a while: when the host leaves first its copies go, and a friend who follows it
        // some 4 s later would leave ours switched on in a place that is just being unloaded.
        std::map<uint32_t, uint32_t> m_rerolled;
        static constexpr uint32_t kRerolledOnMs = 10000, kHostSilentMs = 2000;
        std::set<uint32_t> m_missing;   // the host's NPCs that aren't in our game: copies stand in for them
        std::map<uint32_t, uint32_t> m_missingSince;
        coop::KeptOff m_keptOff;
        void SwitchOffOriginal(TESObjectREFR* own);
        void PutBackOriginal(uint32_t ref);
        void KeepOriginalsOff(uint32_t now);
        bool OursIsMade(uint32_t ref) const;
        void SwitchOffForCopy(uint32_t ref, TESObjectREFR* ours);
        static inline uint32_t s_labSteps = 15;
        static inline bool s_labOld = false;
        static inline bool s_labLeaveHidden = false;
        static inline bool s_labKeepOnlyHere = false;
        static inline uint32_t s_labNotHere = 0;
        static inline bool s_labLoseCopies = false;
        static inline uint32_t s_labDoor = 0;
        uint32_t m_nextMakeAt = 0;
        uint32_t m_madeCount = 0, m_unmadeCount = 0, m_dressed = 0;
        std::map<uint32_t, Watched> m_watched;
        bool m_saidAiRunning = false;
        std::map<uint32_t, coop::CopyKill> m_killed;
        struct ArmedBody { uint32_t weapon = 0, nextTry = 0; int looks = 0; };
        void ArmBody(uint32_t ref, TESObjectREFR* body, uint32_t weapon, uint32_t now);
        std::map<uint32_t, ArmedBody> m_armedBodies;   // host's ref -> the weapon its body has on
        std::map<uint32_t, uint32_t> m_nextRevive;
        std::map<uint32_t, coop::CopyRevive> m_revives;
        struct SwitchedOff { uint32_t since = 0; uint32_t nextTry = 0; uint32_t tries = 0; };
        std::map<uint32_t, SwitchedOff> m_switchedOff;
        std::map<uint32_t, uint32_t> m_localDeaths;
        std::set<uint32_t> m_piled;
        BodySync m_bodies;
        uint32_t m_nextShare = 0;
        uint32_t m_nextStats = 0;
        uint32_t m_brought = 0;
        double m_shareMs = 0;
        uint32_t m_shares = 0;
        double m_updateMs = 0;
        uint32_t m_updates = 0;
        uint32_t m_attacks = 0, m_attacksShown = 0, m_attacksNotShown = 0, m_kills = 0, m_healthSets = 0;
        uint32_t m_healthDrifts = 0;
        uint32_t m_no3DMoves = 0;
        uint32_t m_idles = 0, m_deadHere = 0, m_weapons = 0, m_reloads = 0, m_stoodUp = 0, m_reloadsShown = 0;
        bool m_warnedFull = false;
        bool m_foundNone = true;
        uint32_t m_nextCapNote = 0;
    };
}
