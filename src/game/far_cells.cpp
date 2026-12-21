// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/far_cells.h"

#include "coop/far_area.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/far_interior.h"
#include "log.h"

#include <windows.h>

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <cmath>
#include <cstring>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace game
{
    namespace
    {
        template <typename T>
        T Field(const void* object, uint32_t offset)
        {
            return *reinterpret_cast<const T*>(reinterpret_cast<const uint8_t*>(object) + offset);
        }

        void* Tes() { return *reinterpret_cast<void**>(layout::kTesSingleton); }

        void* WorldSpace()
        {
            TESObjectREFR* player = Player();
            if (!player || !player->parentCell)
                return nullptr;
            return Field<void*>(player->parentCell, layout::kCellWorldSpace);
        }

        void* OutdoorWorld()
        {
            if (void* world = WorldSpace())
                return world;
            return Tes() ? Field<void*>(Tes(), layout::kTesWorldSpace) : nullptr;
        }

        void* CellAt(int x, int y, bool create)
        {
            void* world = OutdoorWorld();
            if (!world)
                return nullptr;
            using CellAtFn = void*(__thiscall*)(void*, int, int);
            void* cell = reinterpret_cast<CellAtFn>(layout::kWorldSpaceCellAt)(world, x, y);
            if (cell || !create)
                return cell;
            void* data = *reinterpret_cast<void**>(addr::kDataHandler);
            using GetOrCreateFn = void*(__thiscall*)(void*, int, int, void*, bool);
            cell = reinterpret_cast<GetOrCreateFn>(layout::kDataHandlerGetOrCreateCell)(data, x, y, world, true);
            if (!cell)
                return nullptr;
            reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kWorldSpaceAddCellRefs)(world, cell);
            reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellSetFlag10)(cell, true);
            LOG_INFO("Far cells: cell %d, %d loaded", x, y);
            return cell;
        }

        int StateOf(void* cell) { return reinterpret_cast<int(__thiscall*)(void*)>(layout::kCellState)(cell); }

        bool InGrid(void* cell)
        {
            void* grid = Field<void*>(Tes(), layout::kTesGridCells);
            if (!grid || !cell)
                return false;
            uint32_t size = Field<uint32_t>(grid, layout::kGridSize);
            void* const* cells = Field<void* const*>(grid, layout::kGridCellArray);
            if (!cells || size == 0 || size > 31)
                return false;
            for (uint32_t i = 0; i < size * size; ++i)
                if (cells[i] == cell)
                    return true;
            return false;
        }

        struct Ours
        {
            void* cell = nullptr;
            void* world = nullptr;
            uint32_t attachedAt = 0;
            int landLooks = 0;
        };
        std::map<std::pair<int, int>, Ours> g_ours;
        using FillSlotFn = void(__thiscall*)(void* tes, uint32_t gridX, uint32_t gridY, int cellX, int cellY);
        FillSlotFn g_fillSlot = nullptr;
        uint32_t g_nextLook = 0;
        uint32_t g_watchBufferUntil = 0;   // the cell buffer is looked at for a while after our last cell went
        bool g_keepIndoors = true;
        bool g_loadLand = true;

        bool TakeOutOfBuffer(void* cell)
        {
            void** buffer = Tes() ? Field<void**>(Tes(), layout::kTesExteriorBuffer) : nullptr;
            unsigned size = *reinterpret_cast<const unsigned*>(addr::kSettingExteriorCellBuffer + addr::kSettingValue);
            return size <= 1024 && coop::TakeOutOfList(buffer, size, cell);
        }

        bool InGrid(void* cell);

        // Letting a cell go must never cost the game one of its grid cells. While the player is indoors, the game
        // keeps its grid cells loaded but detached, at the end of the exterior cell buffer (TES::CullGridCells), and
        // TES::AddToExteriorBuffer pushes the buffer's last cell out and unloads it: one grid cell per far cell let
        // go, still in the grid with no 3D, crashed the grid's land passes on the next frame (+25893A)
        void LetGo(std::pair<int, int> at, Ours o, bool slotFill = false)
        {
            g_watchBufferUntil = GetTickCount() + 60000;
            int state = StateOf(o.cell);
            bool grid = !slotFill && InGrid(o.cell);
            if (grid && WorldSpace() && state == 6 && o.world == WorldSpace())
            {
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kTesAddCellToBuffer)(Tes(), o.cell);
                LOG_INFO("Far cells: cell %d, %d is one of the player's grid cells now: handed to the grid, still "
                    "attached", at.first, at.second);
                g_ours.erase(at);
                return;
            }
            if (grid && !WorldSpace())
            {
                // as the game left it: detached with its physics kept, where it is in the buffer (never taken out)
                if (state == 6 || state == 5)
                    reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellDetach)(o.cell, false);
                LOG_INFO("Far cells: cell %d, %d is one of the player's grid cells (we're indoors): detached as the "
                    "game keeps them (state %d)", at.first, at.second, StateOf(o.cell));
                g_ours.erase(at);
                return;
            }
            if (state == 6 || state == 5)
                reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellDetach)(o.cell, true);
            // indoors, the buffer's end holds the grid: unload the cell here instead (what the buffer would do to it).
            // A cell the game is putting into one of its grid slots stays out of the buffer: the slot takes it as it
            // is, and adding it there mid-fill pushed out a cell the grid had just been given (+18639A)
            if (slotFill)
            {
            }
            else if (WorldSpace() && (o.world == WorldSpace() || InGrid(o.cell)))
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kTesAddCellToBuffer)(Tes(), o.cell);
            else
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kDataHandlerDeleteCell)(
                    *reinterpret_cast<void**>(addr::kDataHandler), o.cell);
            LOG_INFO("Far cells: cell %d, %d let go (state %d)", at.first, at.second, StateOf(o.cell));
            g_ours.erase(at);
        }

        bool GridAround(int& cx, int& cy, int& half)
        {
            void* tes = Tes();
            void* grid = tes ? Field<void*>(tes, layout::kTesGridCells) : nullptr;
            if (!grid || !WorldSpace())
                return false;
            cx = Field<int>(tes, layout::kTesGridCentre);
            cy = Field<int>(tes, layout::kTesGridCentre + 4);
            half = static_cast<int>(Field<uint32_t>(grid, layout::kGridSize) / 2);
            return true;
        }
        bool NearGrid(int x, int y)
        {
            int cx, cy, half;
            if (!GridAround(cx, cy, half))
                return true;
            return coop::NearGrid(x, y, cx, cy, half);
        }

        bool LandInPhysics(void* mopp)
        {
            void* const* bodies = Field<void* const*>(mopp, layout::kMoppBodies);
            uint16_t count = Field<uint16_t>(mopp, layout::kMoppBodyCount);
            if (!bodies || count > 64)
                return false;
            bool any = false;
            for (uint16_t i = 0; i < count; ++i)
            {
                if (!bodies[i])
                    continue;
                void* body = Field<void*>(bodies[i], layout::kHavokObject);
                if (!body || !Field<void*>(body, layout::kHkWorldObjectWorld))
                    return false;
                any = true;
            }
            return any;
        }

        coop::LandState LookAtLand(void* cell)
        {
            coop::LandState s;
            __try
            {
                void* land = Field<void*>(cell, layout::kCellLand);
                s.land = land != nullptr;
                if (!land)
                    return s;
                if (Field<void*>(land, layout::kLandCell) != cell)
                {
                    s.odd = true;
                    return s;
                }
                void* loaded = Field<void*>(land, layout::kLandLoaded);
                s.data = loaded != nullptr;
                s.mesh = loaded && Field<void*>(loaded, 0);
                void* mopp = reinterpret_cast<void*(__fastcall*)(void*)>(layout::kCellGetMopp)(cell);
                s.collision = mopp && reinterpret_cast<bool(__thiscall*)(void*)>(layout::kMoppCreated)(mopp);
                s.placed = s.collision && LandInPhysics(mopp);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                s.odd = true;
            }
            return s;
        }

        // what TES::LoadGridCell and GridCellArray::AttachAllLand3D do for a grid cell after attaching it: read the
        // land, build its 3D and collision, and put the collision in the physics world
        void LoadLand(void* cell)
        {
            void* land = Field<void*>(cell, layout::kCellLand);
            if (!reinterpret_cast<bool(__thiscall*)(void*, bool)>(layout::kLandLoadVertices)(land, true) &&
                Field<void*>(land, layout::kLandLoaded))
                reinterpret_cast<void(__thiscall*)(void*, bool, int)>(layout::kLandUpdateMesh)(land, false, 0);
            if (Field<void*>(land, layout::kLandLoaded))
                reinterpret_cast<void(__thiscall*)(void*)>(layout::kLandAttach3D)(land);
            coop::LandState s = LookAtLand(cell);
            if (s.collision && !s.placed)
                reinterpret_cast<void(__thiscall*)(void*)>(layout::kCellSetupMopp)(cell);
        }

        struct HavokHold
        {
            void* world = reinterpret_cast<void*(__cdecl*)()>(layout::kOutdoorHavokWorld)();
            HavokHold()
            {
                if (world)
                    reinterpret_cast<void(__thiscall*)(void*)>(layout::kHavokBeforeAttach)(world);
            }
            ~HavokHold()
            {
                if (world)
                    reinterpret_cast<void(__thiscall*)(void*, int)>(layout::kHavokAfterAttach)(world, 0);
            }
        };
    }

    int FarCellState(int x, int y)
    {
        void* cell = CellAt(x, y, false);
        return cell ? StateOf(cell) : -1;
    }

    bool IsGridCell(int x, int y) { return InGrid(CellAt(x, y, false)); }

    bool AttachFarCell(int x, int y, std::string& why)
    {
        if (!g_fillSlot)
            return why = "the grid's guard isn't in (InstallFarCellGuard)", false;
        void* world = OutdoorWorld();
        bool indoors = !WorldSpace();
        if (!Tes() || !world)
            return why = "no worldspace", false;
        if (indoors && !g_keepIndoors)
            return why = "indoors", false;
        if (!indoors && NearGrid(x, y))
            return why = "in or next to the player's grid (the grid's to attach)", false;
        void* cell = CellAt(x, y, true);
        if (!cell)
            return why = "no such cell", false;
        int state = StateOf(cell), before = state;
        if (state == 6 || state == 5)
            return why = InGrid(cell) ? "it's one of the player's own grid cells" : "attached already", false;
        void* root = Field<void*>(Tes(), layout::kTesSceneRoot);
        if (!root)
            return why = "no scene root", false;
        bool landLoaded = false;
        {
            HavokHold hold;
            reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kCellAttachStart)(cell, root);
            if (StateOf(cell) == 5)
            {
                reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellAttachFinish)(cell, true);
                if (void* node = reinterpret_cast<void*(__thiscall*)(void*)>(layout::kCellNode)(cell))
                {
                    reinterpret_cast<void(__thiscall*)(void*)>(layout::kNodeAfterAttach)(node);
                    if (!reinterpret_cast<int(__thiscall*)(void*)>(layout::kNodeIsUpdated)(node))
                    {
                        alignas(16) uint8_t update[16] = {};
                        reinterpret_cast<void(__thiscall*)(void*, float, int, int)>(layout::kUpdateDataMake)(update, 0.0f,
                            0, 0);
                        reinterpret_cast<void(__thiscall*)(void*, void*)>(addr::kNiAVObjectUpdate)(node, update);
                    }
                }
                coop::LandState land = LookAtLand(cell);
                LOG_INFO("Far cells: cell %d, %d land at attach: %s", x, y, coop::LandText(land).c_str());
                if (g_loadLand && coop::LandWanted(land))
                {
                    LoadLand(cell);
                    landLoaded = true;
                }
            }
        }
        // after the hold: Havok adds the land's collision to the world only when it is let go
        if (landLoaded)
            LOG_INFO("Far cells: cell %d, %d land after loading: %s", x, y, coop::LandText(LookAtLand(cell)).c_str());
        void* list = reinterpret_cast<uint8_t*>(Tes()) + layout::kTesAttachedList;
        reinterpret_cast<void(__thiscall*)(void*, void**)>(layout::kListPushFront)(list, &cell);
        state = StateOf(cell);
        LOG_INFO("Far cells: cell %d, %d attached (state %d, was %d)", x, y, state, before);
        if (state != 6)
            return why = "its state is " + std::to_string(state) + " after attaching", false;
        g_ours[{x, y}] = {cell, world, GetTickCount()};
        // one of the player's grid cells (we're indoors) stays where the game keeps it in the buffer, for LetGo
        if (!InGrid(cell) && TakeOutOfBuffer(cell))
            LOG_DEBUG("Far cells: cell %d, %d taken out of the cell buffer", x, y);
        return true;
    }

    bool DetachFarCell(int x, int y, std::string& why)
    {
        auto it = g_ours.find({x, y});
        if (it == g_ours.end())
            return why = "not one of ours", false;
        LetGo(it->first, Ours(it->second));
        return true;
    }

    void LetGoOfFarCells()
    {
        while (!g_ours.empty())
            LetGo(g_ours.begin()->first, Ours(g_ours.begin()->second));
    }

    bool LoadFarLand(bool load)
    {
        g_loadLand = load;
        LOG_INFO("Far cells: land %s when a far cell is attached (lab)", load ? "loaded" : "left to the game");
        return load;
    }

    bool KeepFarCellsIndoors(bool keep)
    {
        g_keepIndoors = keep;
        LOG_INFO("Far cells: %s while our player is indoors (lab)", keep ? "kept" : "let go");
        return keep;
    }

    std::string FarCellRefs(int x, int y)
    {
        auto it = g_ours.find({x, y});
        if (it == g_ours.end())
            return "not one of ours";
        const auto* cell = static_cast<const TESObjectCELL*>(it->second.cell);
        std::string actors, others;
        int n = 0;
        for (auto* node = &cell->objectList.m_listHead; node; node = node->next)
        {
            TESObjectREFR* ref = node->data;
            if (!ref)
                continue;
            char id[12];
            snprintf(id, sizeof(id), " %08X", ref->refID);
            if (IsActor(ref))
                actors += id;
            else if (n++ < 8)
                others += id;
        }
        return "state " + std::to_string(StateOf(it->second.cell)) + "; actors:" + (actors.empty() ? " none" : actors) +
            "; others:" + others;
    }

    std::string TesPlace()
    {
        void* tes = Tes();
        if (!tes)
            return "no TES";
        char text[200];
        snprintf(text, sizeof(text), "TES +0x34 current interior %08X, +0x88 worldspace %08X, grid centre %d, %d, "
            "saved grid %d, %d; our player's worldspace %08X",
            Field<void*>(tes, 0x34) ? static_cast<TESForm*>(Field<void*>(tes, 0x34))->refID : 0,
            Field<void*>(tes, layout::kTesWorldSpace) ? static_cast<TESForm*>(Field<void*>(tes, layout::kTesWorldSpace))->refID : 0,
            Field<int>(tes, layout::kTesGridCentre), Field<int>(tes, layout::kTesGridCentre + 4), Field<int>(tes, 0x48),
            Field<int>(tes, 0x4C), WorldSpace() ? static_cast<TESForm*>(WorldSpace())->refID : 0);
        return text;
    }

    void UpdateFarCells(uint32_t now)
    {
        if (g_ours.empty() && static_cast<int32_t>(now - g_watchBufferUntil) >= 0)
            return;
        for (auto& [at, o] : g_ours)
            if (int look = coop::LandLookDue(o.attachedAt, o.landLooks, now); look >= 0 && StateOf(o.cell) == 6)
            {
                o.landLooks = look + 1;
                LOG_INFO("Far cells: cell %d, %d land after %u ms: %s", at.first, at.second, now - o.attachedAt,
                    coop::LandText(LookAtLand(o.cell)).c_str());
            }
        if (static_cast<int32_t>(now - g_nextLook) < 0)
            return;
        g_nextLook = now + 1000;
        for (auto it = g_ours.begin(); it != g_ours.end();)
        {
            auto [at, o] = *it;
            ++it;
            int state = StateOf(o.cell);
            if (g_keepIndoors && !WorldSpace() && o.world == OutdoorWorld())
            {
                if (state != 6)
                {
                    LOG_WARN("Far cells: cell %d, %d (kept while indoors) isn't attached any more (state %d)",
                        at.first, at.second, state);
                    g_ours.erase(at);
                }
                continue;
            }
            if (o.world != WorldSpace())
            {
                LOG_INFO("Far cells: cell %d, %d is in a worldspace we left", at.first, at.second);
                LetGo(at, o);
            }
            else if (state != 6)
            {
                LOG_WARN("Far cells: cell %d, %d isn't attached any more (state %d); forgotten", at.first, at.second,
                    state);
                g_ours.erase(at);
            }
            else if (InGrid(o.cell))
                LetGo(at, o);
            else if (NearGrid(at.first, at.second))
            {
                LOG_INFO("Far cells: cell %d, %d is next to the player's grid now: the grid's to attach", at.first,
                    at.second);
                LetGo(at, o);
            }
            else if (TakeOutOfBuffer(o.cell))
                LOG_WARN("Far cells: cell %d, %d was in the cell buffer (put there by the game); taken out", at.first,
                    at.second);
        }

        static uint32_t s_nextSummary = 0, s_looks = 0, s_beyond = 0;
        void** buffer = Field<void**>(Tes(), layout::kTesExteriorBuffer);
        unsigned size = *reinterpret_cast<const unsigned*>(addr::kSettingExteriorCellBuffer + addr::kSettingValue);
        int cx, cy, half;
        if (buffer && size <= 1024 && GridAround(cx, cy, half))
        {
            unsigned front = static_cast<unsigned>((2 * half + 1) * (2 * half + 1));
            ++s_looks;
            for (unsigned i = front; i < size; ++i)
                if (buffer[i] && StateOf(buffer[i]) == 6)
                {
                    ++s_beyond;
                    const auto* at = static_cast<const TESObjectCELL*>(buffer[i])->cellData;
                    LOG_WARN("Far cells: an attached cell (%d, %d%s) sits at %u in the cell buffer (only the first %u "
                        "should hold attached ones)", at ? static_cast<int>(at->x) : 0, at ? static_cast<int>(at->y) : 0,
                        InGrid(buffer[i]) ? ", in the grid" : "", i, front);
                    break;
                }
        }
        if (static_cast<int32_t>(now - s_nextSummary) >= 0)
        {
            if (s_nextSummary)
                LOG_INFO("Far cells: %zu attached by us; %u looks at the cell buffer (%u slots), %u with an attached "
                    "cell past the grid's slots (30 s)", g_ours.size(), s_looks, size, s_beyond);
            s_nextSummary = now + 30000;
            s_looks = s_beyond = 0;
        }
    }

    namespace
    {
        std::set<std::pair<int, int>> g_area;
        uint32_t g_nextAreaLook = 0, g_nextMemoryNote = 0;
        int CellOf(float v) { return static_cast<int>(std::floor(v / 4096.0f)); }
    }

    bool InFarCell(float x, float y) { return g_ours.count({CellOf(x), CellOf(y)}) != 0; }

    namespace
    {
        // An actor goes back to its far cell only while that cell is still attached by us, with its land's collision
        // in the physics world; land not ready is loaded first, as at the attach (PR #7). A far interior has no land.
        bool ReadyForPutBack(const coop::Pose& to, std::string& land)
        {
            if (to.space != OutdoorWorldId())
                return land = "an interior", true;
            auto it = g_ours.find({CellOf(to.x), CellOf(to.y)});
            if (it == g_ours.end())
                return land = "the cell isn't one of ours any more", false;
            int state = StateOf(it->second.cell);
            if (state != 6)
                return land = "the cell isn't attached (state " + std::to_string(state) + ")", false;
            coop::LandState before = LookAtLand(it->second.cell);
            if (!g_loadLand || !coop::LandWanted(before))
                return land = coop::LandText(before), true;
            {
                HavokHold hold;
                LoadLand(it->second.cell);
            }
            coop::LandState after = LookAtLand(it->second.cell);
            land = coop::LandText(before) + ", loaded first: " + coop::LandText(after);
            LOG_WARN("Far cells: cell %d, %d land wasn't ready for an actor put back there: %s", it->first.first,
                it->first.second, land.c_str());
            return true;
        }
    }

    void KeepFarActorsInPlace(bool farPlaces)
    {
        static std::map<uint32_t, coop::Pose> s_spots;   // actors in far places, where they were last frame
        if (!farPlaces)
        {
            s_spots.clear();
            return;
        }
        static std::vector<TESObjectREFR*> actors;
        actors.clear();
        NearbyActors(actors);
        coop::Pose me{};
        if (!GetPose(Player(), me))
            return;
        std::map<uint32_t, coop::Pose> spots;
        for (TESObjectREFR* a : actors)
        {
            coop::Pose at{};
            if (!a || a == Player() || !GetPose(a, at))
                continue;
            uint32_t id = RefId(a);
            bool inFar = InRunPlace(at.space, at.x, at.y);
            if (auto was = s_spots.find(id); was != s_spots.end() && coop::JumpedOntoPlayer(was->second, at, inFar, me))
            {
                std::string land;
                if (!ReadyForPutBack(was->second, land))
                {
                    LOG_WARN("Far cells: the game put %s (%08X) next to us when we arrived; not put back to %.0f, %.0f "
                        "(%s)", Name(a), id, was->second.x, was->second.y, land.c_str());
                    continue;
                }
                // into its own cell: the game moved it into ours, and set down by position alone it falls through the ground
                if (!MoveIntoPlace(a, was->second))
                    Move(a, was->second);
                spots[id] = was->second;
                LOG_INFO("Far cells: the game put %s (%08X) next to us when we arrived; put it back where the far "
                    "friend is (%.0f, %.0f, %.0f; land %s)", Name(a), id, was->second.x, was->second.y, was->second.z,
                    land.c_str());
                continue;
            }
            if (inFar)
                spots[id] = at;
        }
        s_spots.swap(spots);
    }

    uint32_t OutdoorWorldId()
    {
        void* world = OutdoorWorld();
        return world ? static_cast<TESForm*>(world)->refID : 0;
    }

    bool InRunPlace(uint32_t space, float x, float y)
    {
        return IsFarInterior(space) || (space && space == OutdoorWorldId() && InFarCell(x, y));
    }

    void UpdateFarArea(bool hosting, const std::vector<coop::FriendCell>& friends, uint32_t usedMb, uint32_t now)
    {
        if (static_cast<int32_t>(now - g_nextAreaLook) < 0)
            return;
        g_nextAreaLook = now + 500;
        for (auto it = g_area.begin(); it != g_area.end();)
            it = g_ours.count(*it) ? std::next(it) : g_area.erase(it);

        int cx, cy, half;
        bool outdoors = GridAround(cx, cy, half);
        if (!outdoors && g_keepIndoors && OutdoorWorld())
            cx = cy = 0, half = coop::kNoGrid;
        if (!hosting || (!outdoors && half != coop::kNoGrid))
        {
            for (auto [x, y] : std::set<std::pair<int, int>>(g_area))
            {
                std::string why;
                DetachFarCell(x, y, why);
            }
            if (!g_area.empty())
                LOG_INFO("Far cells: let go of the %zu around friends (not hosting, or no worldspace)", g_area.size());
            g_area.clear();
            return;
        }
        coop::FarPlan plan = coop::PlanFarCells(g_area, friends, cx, cy, half, usedMb);
        for (auto [x, y] : plan.detach)
        {
            std::string why;
            DetachFarCell(x, y, why);
            g_area.erase({x, y});
            LOG_DEBUG("Far cells: let go of cell %d, %d (no friend near it, or next to our grid)", x, y);
        }
        for (auto [x, y] : plan.attach)
        {
            std::string why;
            if (AttachFarCell(x, y, why))
            {
                g_area.insert({x, y});
                LOG_INFO("Far cells: cell %d, %d attached around a friend (%zu now)", x, y, g_area.size());
            }
            else
            {
                LOG_WARN("Far cells: cell %d, %d around a friend not attached: %s", x, y, why.c_str());
                g_nextAreaLook = now + 5000;
            }
        }
        if (plan.memoryFull && static_cast<int32_t>(now - g_nextMemoryNote) >= 0)
        {
            g_nextMemoryNote = now + 60000;
            LOG_WARN("Far cells: our game uses %u MB (over %u): no more cells attached around friends", usedMb,
                coop::kFarMemoryLimitMb);
        }
    }

    namespace
    {
        void __fastcall FillSlotHook(void* tes, void*, uint32_t gridX, uint32_t gridY, int cellX, int cellY)
        {
            if (auto it = g_ours.find({cellX, cellY}); it != g_ours.end())
            {
                LetGo(it->first, Ours(it->second), true);
                g_area.erase({cellX, cellY});
                LOG_INFO("Far cells: cell %d, %d goes into the player's grid: ours detached first", cellX, cellY);
            }
            g_fillSlot(tes, gridX, gridY, cellX, cellY);
        }

        // the game walks its grid cells' land nodes without checking they are there: the two land passes ask each
        // land node for its first child, and ResetAllMultiBoundNodes counts the children of each cell's land node.
        // A grid cell that lost its 3D crashed them (+25893A). No node: no child and no children, which they skip
        long g_noLand = 0;
        void NoteNoLand()
        {
            long n = InterlockedIncrement(&g_noLand);
            if (n == 1 || n % 1000 == 0)
                LOG_WARN("Far cells: the game met a grid cell with no land node and skipped it (%ld times)", n);
        }

        using ChildAtFn = void*(__thiscall*)(void* node, int index);
        void* __fastcall LandChildAt(void* node, void*, int index)
        {
            if (!node)
                return NoteNoLand(), nullptr;
            return reinterpret_cast<ChildAtFn>(layout::kNodeChildAtChecked)(node, index);
        }

        unsigned __fastcall LandChildCount(void* node, void*)
        {
            if (!node)
                return NoteNoLand(), 0;
            return reinterpret_cast<unsigned(__thiscall*)(void*)>(layout::kNodeChildCount)(node);
        }

        struct LandGuard
        {
            uintptr_t from, to, target;
            void* ours;
        };

        int GuardLandPasses()
        {
            const LandGuard guards[] = {
                {layout::kTesHideLandBlendPass, layout::kTesHideLandNormalMap, layout::kNodeChildAtChecked,
                    reinterpret_cast<void*>(&LandChildAt)},
                {layout::kTesHideLandNormalMap, layout::kTesHideLandNormalMapEnd, layout::kNodeChildAtChecked,
                    reinterpret_cast<void*>(&LandChildAt)},
                {layout::kTesResetAllMultiBoundNodes, layout::kTesResetAllMultiBoundNodesEnd, layout::kNodeChildCount,
                    reinterpret_cast<void*>(&LandChildCount)},
            };
            int patched = 0;
            for (const LandGuard& g : guards)
            {
                int found = 0;
                for (uintptr_t at = g.from; at + 5 <= g.to; ++at)
                {
                    auto* p = reinterpret_cast<uint8_t*>(at);
                    if (p[0] == 0xCC && p[1] == 0xCC && p[2] == 0xCC)
                        break;   // the function's end padding
                    if (p[0] != 0xE8)
                        continue;
                    int32_t rel;
                    std::memcpy(&rel, p + 1, 4);
                    if (at + 5 + rel != g.target)
                        continue;
                    DWORD old;
                    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
                        continue;
                    int32_t ours = static_cast<int32_t>(reinterpret_cast<uintptr_t>(g.ours) - (at + 5));
                    std::memcpy(p + 1, &ours, 4);
                    VirtualProtect(p, 5, old, &old);
                    FlushInstructionCache(GetCurrentProcess(), p, 5);
                    ++found;
                    at += 4;
                }
                LOG_INFO("Far cells: %d land-node calls guarded in %08X", found, static_cast<uint32_t>(g.from));
                if (found == 0)
                    LOG_WARN("Far cells: no land-node call found in %08X (another plugin changed it?)",
                        static_cast<uint32_t>(g.from));
                patched += found;
            }
            return patched;
        }
    }

    bool InstallFarCellGuard()
    {
        if (g_fillSlot)
            return true;
        LOG_INFO("Far cells: %d grid land-pass calls guarded against missing land", GuardLandPasses());
        auto* p = reinterpret_cast<uint8_t*>(layout::kTesFillGridSlotCall);
        if (p[0] != 0xE8)
        {
            LOG_ERROR("Far cells: the grid's slot call at %08X isn't as expected (%02X); no far cells",
                static_cast<uint32_t>(layout::kTesFillGridSlotCall), p[0]);
            return false;
        }
        int32_t rel;
        std::memcpy(&rel, p + 1, 4);
        FillSlotFn original = reinterpret_cast<FillSlotFn>(layout::kTesFillGridSlotCall + 5 + rel);
        DWORD old;
        if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
            return false;
        g_fillSlot = original;
        int32_t ours = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&FillSlotHook) - (layout::kTesFillGridSlotCall + 5));
        std::memcpy(p + 1, &ours, 4);
        VirtualProtect(p, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 5);
        if (reinterpret_cast<uintptr_t>(original) != layout::kTesFillGridSlot)
            LOG_INFO("Far cells: another plugin hooks the grid's slot call too; ours goes first and passes on");
        return true;
    }
}
