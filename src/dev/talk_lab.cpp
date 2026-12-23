// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "dev/talk_lab.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"

#include <cstdio>
#include <vector>

namespace dev
{
    namespace addr = game::addr;
    namespace layout = game::layout;

    namespace
    {
        using game::At;
        constexpr uint32_t kMenuState = 0x28, kMenuGoodbye = 0x2C, kMenuOptions = 0x40 + 0x04, kMenuTopics = 0x70;
        constexpr uint32_t kTopicStack = 0x04;   // MenuTopicManager: the list of topic lists, the shown one first
        constexpr uint32_t kTileListIndex = 0xFAC;
        constexpr uintptr_t kDialogMenuClick = 0x007624F0;   // DialogMenu::DoClick(id, tile)

        // a BSSimpleList: the item, then the next node
        using Node = const void* const*;

        void* Menu() { return *reinterpret_cast<void* const*>(addr::kDialogMenu); }

        void Click(void* menu, int id, const void* tile)
        {
            using Fn = void(__thiscall*)(void*, int, const void*);
            reinterpret_cast<Fn>(kDialogMenuClick)(menu, id, tile);
        }

        struct Option { const void* tile; uint32_t info; std::string text; };

        std::vector<Option> Options(const void* menu)
        {
            std::vector<Option> out;
            const void* topics = At<const void*>(menu, kMenuTopics);
            Node shown = topics ? At<Node>(topics, kTopicStack) : nullptr;
            std::vector<const void*> listed;
            // the shown list's first topic is the greeting or the line just said, the options come after it
            for (Node n = shown ? static_cast<Node>(shown[1]) : nullptr; n && n[0] && listed.size() < 64;
                 n = static_cast<Node>(n[1]))
                listed.push_back(n[0]);
            Node item = reinterpret_cast<Node>(static_cast<const char*>(menu) + kMenuOptions);
            for (int guard = 0; item && item[0] && guard < 64; item = static_cast<Node>(item[1]), ++guard)
            {
                const void* tile = *static_cast<const void* const*>(item[0]);
                using GetFloat = float(__thiscall*)(const void*, uint32_t);
                size_t at = tile ? static_cast<size_t>(reinterpret_cast<GetFloat>(addr::kTileGetValueFloat)(tile,
                    kTileListIndex)) : listed.size();
                if (at >= listed.size())
                    continue;
                const void* topic = listed[at];
                const char* text = At<const char*>(topic, 0);
                out.push_back({tile, game::TopicInfoId(At<const void*>(topic, layout::kMenuTopicInfo)),
                    text ? text : ""});
            }
            return out;
        }
    }

    std::string TalkState()
    {
        const void* menu = Menu();
        if (!menu)
            return "closed";
        static const char* const kStates[] = {"zoomin", "load", "options", "speech", "zoomout", "service"};
        uint32_t state = At<uint32_t>(menu, kMenuState);
        char head[160];
        TESObjectREFR* with = game::DialoguePartner();
        std::snprintf(head, sizeof(head), "state=%s goodbye=%u with=%08X line=%08X", state < 6 ? kStates[state] : "?",
            At<uint32_t>(menu, kMenuGoodbye), with ? game::RefId(with) : 0, game::SpokenNow().info);
        std::string out = head;
        if (state == 2)
            for (const Option& o : Options(menu))
            {
                std::snprintf(head, sizeof(head), " | %08X %.80s", o.info, o.text.c_str());
                out += head;
            }
        return out;
    }

    std::string TalkNext()
    {
        void* menu = Menu();
        if (!menu)
            return "closed";
        Click(menu, 0, nullptr);
        return TalkState();
    }

    std::string TalkPick(uint32_t info)
    {
        void* menu = Menu();
        if (!menu)
            return "closed";
        if (At<uint32_t>(menu, kMenuState) != 2)
            return "not picked: no options shown now";
        for (const Option& o : Options(menu))
            if (o.info == info)
            {
                Click(menu, -1, o.tile);
                // the screen ignores clicks for half a second after it shows its options
                return At<uint32_t>(menu, kMenuState) == 2 ? "not picked: too soon" : "picked";
            }
        return "not picked: not an option now";
    }

    std::string ScriptVariable(const char* args)
    {
        unsigned form = 0, var = 0;
        double value = 0;
        int given = sscanf_s(args, "%x %u %lf", &form, &var, &value);
        if (given < 2)
            return "labvar <quest or reference, hex> <variable number> [new value]";
        const void* vars = nullptr;
        TESForm* f = game::LookupForm(form);
        if (f && f->typeID == kFormType_TESQuest)
        {
            const void* locals = At<const void*>(f, layout::kQuestLocals);
            vars = locals ? At<const void*>(locals, layout::kLocalsVars) : nullptr;
        }
        else if (TESObjectREFR* ref = game::LookupRef(form))
        {
            const void* extra = game::ExtraOf(ref, layout::kExtraScript);
            const void* locals = extra ? At<const void*>(extra, layout::kExtraScriptEventList) : nullptr;
            vars = locals ? At<const void*>(locals, layout::kLocalsVars) : nullptr;
        }
        int guard = 0;
        for (Node n = static_cast<Node>(vars); n && n[0] && guard < 1024; n = static_cast<Node>(n[1]), ++guard)
        {
            char* v = static_cast<char*>(const_cast<void*>(n[0]));
            if (At<uint32_t>(v, layout::kVarId) != var)
                continue;
            if (given == 3)
                *reinterpret_cast<double*>(v + layout::kVarValue) = value;
            char out[96];
            std::snprintf(out, sizeof(out), "var %08X %u = %g", form, var, At<double>(v, layout::kVarValue));
            return out;
        }
        return "no such variable here";
    }
}
