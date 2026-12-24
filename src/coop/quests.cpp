// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/quests.h"

#include <cstring>

namespace coop
{
    QuestNews CompareQuest(const net::QuestState& before, const net::QuestState& after)
    {
        QuestNews news;
        auto newly = [&](uint8_t flag) { return !(before.flags & flag) && (after.flags & flag); };
        news.added = newly(kQuestShown);
        news.completed = newly(kQuestCompleted);
        news.failed = newly(kQuestFailed);
        for (const net::QuestObjective& o : after.objectives)
        {
            uint8_t was = 0;
            for (const net::QuestObjective& b : before.objectives)
                if (b.id == o.id)
                    was = b.status;
            if ((o.status & 1) && !(was & 1))
                news.shown.push_back(o.id);
            if ((o.status & 2) && !(was & 2))
                news.finished.push_back(o.id);
        }
        return news;
    }

    bool IsGameFile(const std::string& name)
    {
        static const char* const kFiles[] = {"FalloutNV.esm", "DeadMoney.esm", "HonestHearts.esm", "OldWorldBlues.esm",
            "LonesomeRoad.esm", "GunRunnersArsenal.esm", "ClassicPack.esm", "MercenaryPack.esm", "TribalPack.esm",
            "CaravanPack.esm"};
        for (const char* f : kFiles)
            if (_stricmp(f, name.c_str()) == 0)
                return true;
        return false;
    }

    bool FromGameFile(uint32_t formId, const std::vector<std::string>& loadOrder)
    {
        size_t index = formId >> 24;
        return index < loadOrder.size() && IsGameFile(loadOrder[index]);
    }

    bool IsPerPlayerQuest(uint32_t formId, const std::vector<std::string>& loadOrder)
    {
        struct PerPlayer { const char* file; uint32_t id; };
        static const PerPlayer kQuests[] = {
            {"DeadMoney.esm", 0x006E93},
            {"DeadMoney.esm", 0x00E882},
            {"DeadMoney.esm", 0x00C543},
            {"DeadMoney.esm", 0x013F58},
            {"FalloutNV.esm", 0x0CE959},
            // Each follows where one player is, and ends an effect on that player's screen
            {"FalloutNV.esm", 0x161869},      // Hidden Valley's dust storm (its door and triggers start it)
            {"FalloutNV.esm", 0x14B0C8},      // the cave entrances' fade
            {"FalloutNV.esm", 0x16511C},      // the Friend of the Night perk's night sight
            {"OldWorldBlues.esm", 0x004172},  // the Big MT's radar fence
            // Each uses up something that one player carries, for that player
            {"FalloutNV.esm", 0x174095},      // the Vault 13 canteen's sips (from Classic Pack, under the game's own number)
            {"LonesomeRoad.esm", 0x00CDCE},   // the auto-inject stimpaks and the tourniquet
            {"OldWorldBlues.esm", kStealthSuitQuest},   // the stealth suit's voice, stimpaks and Med-X
        };
        size_t index = formId >> 24;
        if (index >= loadOrder.size())
            return false;
        for (const PerPlayer& q : kQuests)
            if ((formId & 0xFFFFFF) == q.id && _stricmp(loadOrder[index].c_str(), q.file) == 0)
                return true;
        return false;
    }

    bool HealsEveryone(uint32_t spell, const std::vector<std::string>& loadOrder)
    {
        struct RestUp { const char* file; uint32_t id; };
        static const RestUp kSpells[] = {
            {"FalloutNV.esm", 0x1768BC},      // VMQ03RestUp
            {"DeadMoney.esm", 0x01402D},      // NVDLC01RestUp
            {"HonestHearts.esm", 0x010139},   // NVDLC02RestUp
            {"OldWorldBlues.esm", 0x00C6DC},  // NVDLC03RestUp
            {"LonesomeRoad.esm", 0x009239},   // NVDLC04RestUp
        };
        const size_t index = spell >> 24;
        if (index >= loadOrder.size())
            return false;
        for (const RestUp& r : kSpells)
            if ((spell & 0xFFFFFF) == r.id && _stricmp(loadOrder[index].c_str(), r.file) == 0)
                return true;
        return false;
    }

    bool SuitQuietEnds(bool quiet, uint32_t now, uint32_t& since)
    {
        if (!quiet)
            since = 0;
        else if (!since)
            since = now ? now : 1;
        else if (now - since >= kSuitQuietMs)
        {
            since = 0;
            return true;
        }
        return false;
    }

    bool HostRunsQuestsOf(uint32_t formId, const std::vector<std::string>& loadOrder,
        const std::vector<std::string>& questMods)
    {
        size_t index = formId >> 24;
        if (index >= loadOrder.size() || IsPerPlayerQuest(formId, loadOrder))
            return false;
        if (IsGameFile(loadOrder[index]))
            return true;
        for (const std::string& mod : questMods)
            if (_stricmp(mod.c_str(), loadOrder[index].c_str()) == 0)
                return true;
        return false;
    }

    bool SharesVariablesOf(uint32_t formId, const std::vector<std::string>& loadOrder,
        const std::vector<std::string>& questMods)
    {
        // DisguiseFactionPulseQuest keeps what each faction thought of the player who put a disguise on
        constexpr uint32_t kDisguise = 0x1411A8;
        size_t index = formId >> 24;
        if (index < loadOrder.size() && (formId & 0xFFFFFF) == kDisguise &&
            _stricmp(loadOrder[index].c_str(), "FalloutNV.esm") == 0)
            return false;
        return HostRunsQuestsOf(formId, loadOrder, questMods);
    }

    bool TakesFriendProgress(uint32_t formId, const std::vector<std::string>& loadOrder,
        const std::vector<std::string>& questMods)
    {
        // These follow where the player is or what they wear, to place people and start chance encounters around
        // them; two players' values mixed would place them for neither.
        struct AroundPlayer { const char* file; uint32_t id; };
        static const AroundPlayer kQuests[] = {
            {"FalloutNV.esm", 0x11F8A2},      // VStreetFluffNPC
            {"FalloutNV.esm", 0x11F460},      // VVault21FluffNPC
            {"FalloutNV.esm", 0x129014},      // VStreetCombat
            {"FalloutNV.esm", 0x168A86},      // VGenericTimer
            {"FalloutNV.esm", 0x17BA14},      // VFactionSquad
            {"DeadMoney.esm", 0x005DCB},      // NVDLC01HoloSupport
            {"HonestHearts.esm", 0x009B5A},   // NVDLC02Enc
            {"HonestHearts.esm", 0x00E862},   // NVDLC02Eve
            {"HonestHearts.esm", 0x00F2C8},   // NVDLC02MQ04Timer2
            {"OldWorldBlues.esm", 0x00A755},  // NVDLC03Enc
        };
        if (!SharesVariablesOf(formId, loadOrder, questMods))
            return false;
        for (const AroundPlayer& q : kQuests)
            if ((formId & 0xFFFFFF) == q.id && _stricmp(loadOrder[formId >> 24].c_str(), q.file) == 0)
                return false;
        return true;
    }

    bool WaitsForHost(uint32_t script, const std::vector<std::string>& loadOrder)
    {
        // Areas (and one item) that note they are done, and also start a scene, bring people in or move them, which only
        // happens in the game of whoever is there. The note alone, from a friend, would leave the host's story without it.
        struct Script { const char* file; uint32_t id; };
        static const Script kScripts[] = {
            {"FalloutNV.esm", 0x17B773},  // the Thorn: a fight the player sits out
            {"FalloutNV.esm", 0x1790F7},  // Ringo at the Crimson Caravan
            {"FalloutNV.esm", 0x173F94},  // the Prospector's Den
            {"FalloutNV.esm", 0x171B96},  // Goodsprings: Trudy and Joe Cobb once Sunny is dead
            {"FalloutNV.esm", 0x16AEF3},  // Freeside: the gate's Securitrons and the tourist
            {"FalloutNV.esm", 0x16AD04},  // Goodsprings: the same, from Sunny
            {"FalloutNV.esm", 0x16A93D},  // the Strip: street scene 1
            {"FalloutNV.esm", 0x16A93C},  // the Strip: street scenes
            {"FalloutNV.esm", 0x169E13},  // the first star bottle cap: Malcolm Holmes
            {"FalloutNV.esm", 0x1690B2},  // Ted Gunderson in the penthouse
            {"FalloutNV.esm", 0x16475C},  // Cottonwood Cove's doors by day and night
            {"FalloutNV.esm", 0x163C1B},  // the tumbleweed ranch's nightkin
            {"FalloutNV.esm", 0x1630CC},  // out of Caesar's tent: Benny, Arcade
            {"FalloutNV.esm", 0x1628F4},  // Freeside: the alley trap
            {"FalloutNV.esm", 0x1628F2},  // Freeside: what a good or bad name brings, east
            {"FalloutNV.esm", 0x1628F1},  // the same, north
            {"FalloutNV.esm", 0x161E53},  // the ending
            {"FalloutNV.esm", 0x1618C4},  // Cass's caravans
            {"FalloutNV.esm", 0x16007A},  // Hidden Valley's bunker blows up
            {"FalloutNV.esm", 0x15D849},  // Raul on Ranger Andy
            {"FalloutNV.esm", 0x15B7A6},  // the Strip: street scenes
            {"FalloutNV.esm", 0x15977F},  // Victor comes to help
            {"FalloutNV.esm", 0x158351},  // the Lucky 38: Emily Ortal
            {"FalloutNV.esm", 0x157EF1},  // Hoover Dam: the anti-aircraft gun
            {"FalloutNV.esm", 0x1579A1},  // Hoover Dam: the control room's guards
            {"FalloutNV.esm", 0x157375},  // Caesar's tent
            {"FalloutNV.esm", 0x154239},  // Hoover Dam: the Securitrons' vault
            {"FalloutNV.esm", 0x1541E3},  // the Strip: street scene 2
            {"FalloutNV.esm", 0x15356A},  // Mister Holdout
            {"FalloutNV.esm", 0x151E3B},  // the Strip: street scene 2
            {"FalloutNV.esm", 0x148A31},  // Jacobstown's mercenaries
            {"FalloutNV.esm", 0x1483FA},  // after the Legate: General Oliver's entrance
            {"FalloutNV.esm", 0x147347},  // Hoover Dam: who comes in the power plants
            {"FalloutNV.esm", 0x147345},  // the same
            {"FalloutNV.esm", 0x145EB9},  // Kimball's visit: the sniper
            {"FalloutNV.esm", 0x144EB4},  // Red Rock: the ambush on Karl
            {"FalloutNV.esm", 0x142A7D},  // the Legate
            {"FalloutNV.esm", 0x140C95},  // General Oliver
            {"FalloutNV.esm", 0x140C94},  // after General Oliver
            {"FalloutNV.esm", 0x13D488},  // Kimball's visit: the roof's guard
            {"FalloutNV.esm", 0x13A354},  // Hoover Dam: the NCR's lines
            {"FalloutNV.esm", 0x1382A0},  // Hoover Dam: the Legion falls back
            {"FalloutNV.esm", 0x135B40},  // the Thorn, to 1347CF
            {"FalloutNV.esm", 0x134FEB},
            {"FalloutNV.esm", 0x134FE9},
            {"FalloutNV.esm", 0x134FD9},
            {"FalloutNV.esm", 0x134FD8},
            {"FalloutNV.esm", 0x134FD7},
            {"FalloutNV.esm", 0x1347D0},
            {"FalloutNV.esm", 0x1347CF},
            {"FalloutNV.esm", 0x133F26},  // Hoover Dam: the Remnants for the Legion
            {"FalloutNV.esm", 0x133074},  // the same for the NCR
            {"FalloutNV.esm", 0x131F99},  // the Fort's gate: Benny and the chip
            {"FalloutNV.esm", 0x1299A8},  // Heck Gunderson's arrest
            {"FalloutNV.esm", 0x12937C},  // Freeside: the NCR squad
            {"FalloutNV.esm", 0x11E65E},  // out of Doc Mitchell's house
            {"FalloutNV.esm", 0x119786},  // Freeside: the gate's Securitrons
            {"FalloutNV.esm", 0x119505},  // Ted Gunderson back with his father
            {"FalloutNV.esm", 0x10521F},  // Joe Cobb and Trudy
            {"FalloutNV.esm", 0x0FF57B},  // Nellis: the gate
            {"FalloutNV.esm", 0x0FD11A},  // Captain Curtis turns on the player
            {"FalloutNV.esm", 0x0FB4DE},  // McCarran: out of Silus's room
            {"FalloutNV.esm", 0x0FB4DD},  // McCarran: into Silus's room
            {"FalloutNV.esm", 0x0F8291},  // the monorail
            {"FalloutNV.esm", 0x0F6271},  // Captain Curtis's radio
            {"FalloutNV.esm", 0x0E8D17},  // Primm: the Vikki and Vance robot
            {"FalloutNV.esm", 0x0E88BA},  // Vault 11's chair
            {"FalloutNV.esm", 0x0E88B7},  // Vault 11's chamber
            {"FalloutNV.esm", 0x0E27E0},  // Hidden Valley's outer room
            {"FalloutNV.esm", 0x0D7F5F},  // the attack on the NCRCF
            {"FalloutNV.esm", 0x06919D},  // Benny's ambush
            {"DeadMoney.esm", 0x012669},  // the vault blows up
            {"DeadMoney.esm", 0x00F226},  // Dean Domino
            {"DeadMoney.esm", 0x00C736},  // the casino's lobby
            {"DeadMoney.esm", 0x00130E},  // the villa's fountain
            {"HonestHearts.esm", 0x011176},  // the Narrows: fast travel again
            {"HonestHearts.esm", 0x010A17},  // the Ghost of She
            {"HonestHearts.esm", 0x00F30B},  // Joshua Graham
            {"HonestHearts.esm", 0x00DD6A},  // the cairns' map markers
            {"HonestHearts.esm", 0x00A7CC},  // round the ambush into Zion
            {"OldWorldBlues.esm", 0x013647},  // the X-2 remarks
            {"OldWorldBlues.esm", 0x013640},  // the X-13 remarks
            {"OldWorldBlues.esm", 0x01363D},  // the X-8 remarks
            {"OldWorldBlues.esm", 0x0038C8},  // the arrival
            {"LonesomeRoad.esm", 0x00DBF2},  // ED-E is taken
            {"LonesomeRoad.esm", 0x00CD49},  // ED-E comes back
            {"LonesomeRoad.esm", 0x009714},  // ED-E's logs, to 00970E
            {"LonesomeRoad.esm", 0x009713},
            {"LonesomeRoad.esm", 0x009712},
            {"LonesomeRoad.esm", 0x009710},
            {"LonesomeRoad.esm", 0x00970E},
            {"LonesomeRoad.esm", 0x009235},  // the slides
            {"LonesomeRoad.esm", 0x0087E5},  // Ulysses speaks
            {"LonesomeRoad.esm", 0x0086BD},  // the High Road
            {"LonesomeRoad.esm", 0x003E27},  // the tunnelers' cave
        };
        size_t index = script >> 24;
        if (index >= loadOrder.size())
            return false;
        for (const Script& s : kScripts)
            if ((script & 0xFFFFFF) == s.id && _stricmp(loadOrder[index].c_str(), s.file) == 0)
                return true;
        return false;
    }

    bool WaitsTillAllAreAway(uint32_t script, const std::vector<std::string>& loadOrder)
    {
        // Only those that ask for the distance for nothing else. Where it also asks whether the player is near, the
        // answer would start things that so far need the host.
        return !(script >> 24) && !loadOrder.empty() && _stricmp(loadOrder[0].c_str(), "FalloutNV.esm") == 0 &&
            (script == 0x15D791 ||   // Janet of the Crimson Caravan: dies under the artillery, or goes to Jack
            script == 0x165AF1 ||    // Vulpes and his men leave Nipton
            script == 0x17B77C);     // the fiends in North Vegas
    }

    bool RunsForFriend(uint32_t script, const std::vector<std::string>& loadOrder)
    {
        // Areas that bring people in, open or close things or move a quest on, for whoever comes first. Not here: those
        // that move, gas or talk to the player who is there, scenery that follows one player, chance encounters, traps.
        struct Script { const char* file; uint32_t id; };
        static const Script kScripts[] = {
            {"FalloutNV.esm", 0x17B589},  // Hoover Dam for the Legion: the attack
            {"FalloutNV.esm", 0x177740},
            {"FalloutNV.esm", 0x14F0EE},  // Hidden Valley: the paladins who wait for Veronica
            {"FalloutNV.esm", 0x158641},  // Hoover Dam for Mr. House or Yes Man
            {"FalloutNV.esm", 0x157F0B},
            {"FalloutNV.esm", 0x157EF4},
            {"FalloutNV.esm", 0x1554E9},
            {"FalloutNV.esm", 0x161F0A},
            {"FalloutNV.esm", 0x14F083},
            {"FalloutNV.esm", 0x14E94F},
            {"FalloutNV.esm", 0x14E94E},
            {"FalloutNV.esm", 0x14E94B},
            {"FalloutNV.esm", 0x14C655},
            {"FalloutNV.esm", 0x14AE23},
            {"FalloutNV.esm", 0x14AE20},
            {"FalloutNV.esm", 0x13B152},
            {"FalloutNV.esm", 0x148088},
            {"FalloutNV.esm", 0x148086},
            {"FalloutNV.esm", 0x14807E},
            {"FalloutNV.esm", 0x140C96},
            {"FalloutNV.esm", 0x141148},
            {"FalloutNV.esm", 0x154239},  // Hoover Dam: the Securitrons' vault
            {"FalloutNV.esm", 0x13A354},  // Hoover Dam for the NCR: each stretch of the dam
            {"FalloutNV.esm", 0x137A77},  // the Legion on the flank, the Boomers, the Khans, the vertibirds
            {"FalloutNV.esm", 0x1377A0},
            {"FalloutNV.esm", 0x13779F},
            {"FalloutNV.esm", 0x133F29},
            {"FalloutNV.esm", 0x133F26},
            {"FalloutNV.esm", 0x133074},
            {"FalloutNV.esm", 0x131F99},  // the Fort: arrival
            {"FalloutNV.esm", 0x117E77},  // the messengers of the NCR and Ambassador Crocker
            {"FalloutNV.esm", 0x11C0BA},
            {"FalloutNV.esm", 0x116F13},  // the Ultra-Luxe: the White Gloves' ambush
            {"FalloutNV.esm", 0x0E27E0},  // Hidden Valley: the outer rooms
            {"FalloutNV.esm", 0x0A418D},
            {"FalloutNV.esm", 0x0A4190},
            {"FalloutNV.esm", 0x14F0EF},
            {"FalloutNV.esm", 0x1298AD},  // Camp Forlorn Hope
            {"FalloutNV.esm", 0x0D7F5F},  // the NCR prison: the attack
            {"FalloutNV.esm", 0x0FDA84},  // Camp McCarran: the cell
            {"FalloutNV.esm", 0x0FF57B},  // Nellis: the gate
            {"FalloutNV.esm", 0x174774},  // Goodsprings: Trudy and Joe Cobb
            {"FalloutNV.esm", 0x16AD04},
            {"FalloutNV.esm", 0x171B96},
            {"FalloutNV.esm", 0x10521F},
            {"FalloutNV.esm", 0x144EB4},  // Red Rock Canyon: the ambush
            {"FalloutNV.esm", 0x148A31},  // Jacobstown: the mercenaries
            {"FalloutNV.esm", 0x13BF55},  // Nipton: the Legion
            {"FalloutNV.esm", 0x06919D},  // the Tops: Benny's ambush
            {"FalloutNV.esm", 0x0F8291},  // Camp McCarran: the monorail and the control tower
            {"FalloutNV.esm", 0x0F6271},
            {"FalloutNV.esm", 0x0FD11A},
            {"FalloutNV.esm", 0x173F94},  // the Prospector's Den
            {"FalloutNV.esm", 0x1735C1},  // Veronica's talks
            {"FalloutNV.esm", 0x176267},
            {"FalloutNV.esm", 0x151E7F},  // the Tops: the winner's suite
            {"FalloutNV.esm", 0x1618C4},  // Cass's caravans
            {"FalloutNV.esm", 0x1628F4},  // Freeside: the alley
            {"FalloutNV.esm", 0x1790F7},  // Ringo at the Crimson Caravan
            {"FalloutNV.esm", 0x127467},  // Joana and Carlitos, Clanden
            {"FalloutNV.esm", 0x12084E},
            {"FalloutNV.esm", 0x158351},  // the Lucky 38: Emily
            {"FalloutNV.esm", 0x0E8D17},  // Vikki and Vance
            {"FalloutNV.esm", 0x15EECA},  // the Hidden Supply Cave
            {"FalloutNV.esm", 0x1330F9},  // Vault 34
            {"FalloutNV.esm", 0x1330F6},
            {"HonestHearts.esm", 0x010A17},  // Zion: the Ghost of She
            {"HonestHearts.esm", 0x00F8D3},  // Zion: Pine Creek and Three Marys
            {"HonestHearts.esm", 0x00DA45},
            {"HonestHearts.esm", 0x00B754},
            {"HonestHearts.esm", 0x00B6A1},
            {"HonestHearts.esm", 0x00B3D7},
            {"HonestHearts.esm", 0x00B3D6},
            {"HonestHearts.esm", 0x009ECB},
            {"HonestHearts.esm", 0x0099CE},
            {"HonestHearts.esm", 0x00A361},
            {"HonestHearts.esm", 0x0095E6},
            {"HonestHearts.esm", 0x00F30B},  // Angel Cave: Joshua Graham
            {"DeadMoney.esm", 0x012669},  // the vault: the explosions
            {"DeadMoney.esm", 0x00C736},  // the lobby, the villa
            {"DeadMoney.esm", 0x013A7A},
            {"DeadMoney.esm", 0x013A79},
            {"OldWorldBlues.esm", 0x012D5D},  // the Think Tank's door, X-8
            {"OldWorldBlues.esm", 0x00F083},
            {"LonesomeRoad.esm", 0x00DDD3},  // camps, silos and roads
            {"LonesomeRoad.esm", 0x00D911},
            {"LonesomeRoad.esm", 0x00B64B},
            {"LonesomeRoad.esm", 0x00B6AF},
            {"LonesomeRoad.esm", 0x00DC6A},
            {"LonesomeRoad.esm", 0x00DC45},
            {"LonesomeRoad.esm", 0x009380},
            {"LonesomeRoad.esm", 0x008997},
            {"LonesomeRoad.esm", 0x008C0A},
            {"LonesomeRoad.esm", 0x00D781},
            {"LonesomeRoad.esm", 0x00D782},
            {"LonesomeRoad.esm", 0x00E109},
            {"LonesomeRoad.esm", 0x003E27},
            {"LonesomeRoad.esm", 0x0086BD},
            {"LonesomeRoad.esm", 0x00A90C},
            {"LonesomeRoad.esm", 0x008950},
            {"LonesomeRoad.esm", 0x00C830},
        };
        size_t index = script >> 24;
        if (index >= loadOrder.size())
            return false;
        for (const Script& s : kScripts)
            if ((script & 0xFFFFFF) == s.id && _stricmp(loadOrder[index].c_str(), s.file) == 0)
                return true;
        return false;
    }

    std::vector<std::string> WithStoryMods(const std::vector<std::string>& listed,
        const std::vector<std::string>& loadOrder)
    {
        static const char* const kStoryMods[] = {"TaleOfTwoWastelands.esm", "NewCalifornia.esm"};
        std::vector<std::string> mods = listed;
        for (const char* story : kStoryMods)
        {
            bool loaded = false, already = false;
            for (const std::string& f : loadOrder)
                loaded |= _stricmp(f.c_str(), story) == 0;
            for (const std::string& m : mods)
                already |= _stricmp(m.c_str(), story) == 0;
            if (loaded && !already)
                mods.push_back(story);
        }
        return mods;
    }
}
