// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/far_cells.h"
#include "game/built_cells.h"
#include "game/scene_graph.h"

#include "coop/far_area.h"

#include "game/addresses.h"
#include "game/cell_wait.h"
#include "game/game.h"
#include "game/internal.h"
#include "game/navmesh_guard.h"
#include "game/far_interior.h"
#include "game/second_world.h"
#include "game/physics_guard.h"
#include "game/purge_guard.h"
#include "crash.h"
#include "log.h"
#include "dev/half_loaded.h"

#include <windows.h>

#include "nvse/PluginAPI.h"
#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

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

        void* CellAt(void* world, int x, int y, bool create)
        {
            if (!world)
                return nullptr;
            using CellAtFn = void*(__thiscall*)(void*, int, int);
            // Only looking must not read the cell. That was done for every place an NPC or a friend was in, at any
            // moment: it clashed with the loading thread reading one (+4DDCA), and left saved changes of what was in
            // the cell waiting for the game's next look at them, by when it could be freed (a save load, 2026-12-22)
            if (!create)
                return reinterpret_cast<CellAtFn>(layout::kWorldSpaceCellAt)(world, x, y);
            ThrowNavMeshesAway();
            void* cell = reinterpret_cast<CellAtFn>(layout::kWorldSpaceLoadCell)(world, x, y);
            if (cell)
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
        void* CellAt(int x, int y, bool create) { return CellAt(OutdoorWorld(), x, y, create); }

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
        bool g_forgetUnloaded = true;
        bool g_guardBuffer = true;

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
            g_ours.erase(at);   // first: the calls below can unload it, or others of ours
            int state = StateOf(o.cell);
            bool grid = !slotFill && InGrid(o.cell);
            if (grid && WorldSpace() && state == 6 && o.world == WorldSpace())
            {
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kTesAddCellToBuffer)(Tes(), o.cell);
                LOG_INFO("Far cells: cell %d, %d is one of the player's grid cells now: handed to the grid, still "
                    "attached", at.first, at.second);
                return;
            }
            if (grid && !WorldSpace())
            {
                // as the game left it: detached with its physics kept, where it is in the buffer (never taken out)
                if (state == 6 || state == 5)
                    reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellDetach)(o.cell, false);
                LOG_INFO("Far cells: cell %d, %d is one of the player's grid cells (we're indoors): detached as the "
                    "game keeps them (state %d)", at.first, at.second, StateOf(o.cell));
                return;
            }
            if (state == 6 || state == 5)
                reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellDetach)(o.cell, true);
            // indoors, the buffer's end holds the grid: unload the cell here instead (what the buffer would do to it).
            // A cell the game is putting into one of its grid slots stays out of the buffer: the slot takes it as it
            // is, and adding it there mid-fill pushed out a cell the grid had just been given (+18639A)
            const char* where = "to the cell buffer";
            if (slotFill)
            {
                where = "to the grid slot";
                if (state == 6)
                    NoteBuiltCell(o.cell);
            }
            else if (WorldSpace() && (o.world == WorldSpace() || InGrid(o.cell)))
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kTesAddCellToBuffer)(Tes(), o.cell);
            else
            {
                where = "unloaded";
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kDataHandlerDeleteCell)(
                    *reinterpret_cast<void**>(addr::kDataHandler), o.cell);
            }
            LOG_INFO("Far cells: cell %d, %d let go (was state %d; %s)", at.first, at.second, state, where);
        }

        // The game unloads cells of ours too, and frees them: with our player indoors, a far cell can be one of the
        // cells of the player's own grid, which the game keeps and throws out when they come back outdoors elsewhere
        // (seen each time, 2026-12-22). What we kept then pointed at freed memory: any state could be read there, and
        // on a 6 we detached whatever lay there by then (the game froze in it). So a cell stops being ours the
        // moment the game unloads it, before anything of it is freed.
        void Forget(void* cell, const char* how)
        {
            static std::atomic<int> s_said{0};
            NoteThread("Unloading a cell", s_said);
            ForgetBuiltCell(cell);
            if (!g_forgetUnloaded)
                return;
            ForgetFarInterior(cell, how);
            if (ForgetSecondWorldCell(cell, how))
                return;
            for (auto it = g_ours.begin(); it != g_ours.end(); ++it)
                if (it->second.cell == cell)
                {
                    LOG_INFO("Far cells: cell %d, %d: the game %s it (state %d%s%s); not ours any more",
                        it->first.first, it->first.second, how, StateOf(cell), WorldSpace() ? "" : ", we're indoors",
                        Tes() && InGrid(cell) ? ", in the grid" : "");
                    g_ours.erase(it);
                    return;
                }
        }

        // The exterior cell buffer holds the grid's cells first and unused ones after them, and a cell put into it pushes
        // the last one out, which is unloaded and freed. Our far cells upset that order (2026-12-22): when the player
        // nears the next cell, the game puts the cells ahead in the buffer, and the ones we have attached already go to
        // the very front. The grid's cells slid back past the unused ones, and letting go of a friend's far cells pushed
        // one out while it was still in the grid: the game read freed memory on the next frame (+25893A). So a far cell
        // never goes in while it is ours, and what is pushed out is never one of the grid's or an attached one.
        using AddToBufferFn = void(__thiscall*)(void* tes, void* cell);
        AddToBufferFn g_addToBuffer = nullptr;

        void __fastcall AddToBufferHook(void* tes, void*, void* cell)
        {
            if (g_guardBuffer)
            {
                for (const auto& [at, o] : g_ours)
                    if (o.cell == cell && StateOf(cell) == 6 && !InGrid(cell))
                    {
                        LOG_DEBUG("Far cells: cell %d, %d stays out of the cell buffer (the game was putting it there)",
                            at.first, at.second);
                        return;
                    }
                void** buffer = Field<void**>(tes, layout::kTesExteriorBuffer);
                unsigned size = *reinterpret_cast<const unsigned*>(addr::kSettingExteriorCellBuffer + addr::kSettingValue);
                if (buffer && size && size <= 1024 && std::find(buffer, buffer + size, cell) == buffer + size)
                {
                    void* last = buffer[size - 1];
                    if (!coop::FreeTheLastPlace(buffer, size, [](void* c) { return StateOf(c) >= 5 || InGrid(c); }))
                        LOG_WARN("Far cells: every cell in the cell buffer (%u slots) is in use", size);
                    else if (last != buffer[size - 1])
                    {
                        static uint32_t s_times = 0;
                        if (++s_times == 1 || s_times % 100 == 0)
                            LOG_INFO("Far cells: one of the player's grid cells was next to be pushed out of the cell "
                                "buffer; an unused one goes instead (%u times)", s_times);
                    }
                }
            }
            g_addToBuffer(tes, cell);
        }

        // TES::AddToBuffer's call of AddToExteriorBuffer: every outdoor cell put in the buffer comes through it
        bool GuardBuffer()
        {
            for (uintptr_t at = layout::kTesAddCellToBuffer; at < layout::kTesAddCellToBuffer + 0x40 && !g_addToBuffer; ++at)
            {
                int32_t rel;
                std::memcpy(&rel, reinterpret_cast<const void*>(at + 1), 4);
                if (*reinterpret_cast<const uint8_t*>(at) == 0xE8 && at + 5 + rel == layout::kTesAddToExteriorBuffer)
                    HookCall(at, reinterpret_cast<const void*>(&AddToBufferHook), g_addToBuffer);
            }
            return g_addToBuffer != nullptr;
        }

        using RunScriptsFn = void(__thiscall*)(void*);
        RunScriptsFn g_runScripts = nullptr;
        Cmd_Execute g_gameModeBlock = nullptr;
        std::atomic<DWORD> g_elsewhereThread{0};   // the thread that runs scripts without our player there; 0: none

        // "begin GameMode" of an object's script (a quest's has no object)
        bool GameModeBlock(COMMAND_ARGS)
        {
            if (thisObj && g_elsewhereThread == GetCurrentThreadId())
            {
                *result = 0;
                return true;
            }
            return g_gameModeBlock(PASS_COMMAND_ARGS);
        }

        // The game runs the objects' scripts once more as it puts a new grid of cells in, before our player is there. A
        // cell we had attached for a friend is loaded by then
        void __fastcall RunScriptsOnReload(void* tes, void*)
        {
            const TESObjectREFR* player = Player();
            if (player && player->parentCell && !InGrid(player->parentCell))
            {
                PlayerElsewhere elsewhere;
                g_runScripts(tes);
            }
            else
                g_runScripts(tes);
        }

        bool GuardScriptsWithoutUs()
        {
            if (g_runScripts)
                return true;
            auto* block = reinterpret_cast<CommandInfo*>(addr::kScriptBlocks);
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const void*>(layout::kReloadGridRunScriptsCall + 1), 4);
            if (!block->longName || _stricmp(block->longName, "GameMode") != 0 || !block->execute ||
                *reinterpret_cast<const uint8_t*>(layout::kReloadGridRunScriptsCall) != 0xE8 ||
                layout::kReloadGridRunScriptsCall + 5 + rel != layout::kTesRunScripts ||
                !HookCall(layout::kReloadGridRunScriptsCall, reinterpret_cast<const void*>(&RunScriptsOnReload), g_runScripts))
                return false;
            DWORD was;
            VirtualProtect(&block->execute, sizeof(Cmd_Execute), PAGE_READWRITE, &was);
            g_gameModeBlock = block->execute;
            block->execute = &GameModeBlock;
            VirtualProtect(&block->execute, sizeof(Cmd_Execute), was, &was);
            return true;
        }

        uint8_t* g_unloadCell = nullptr;
        uint8_t* g_destroyCell = nullptr;

        void __fastcall UnloadCellHook(void* data, void*, void* cell)
        {
            Forget(cell, "unloads");
            if (cell && Tes() && WorldSpace() && InGrid(cell))
            {
                const auto* at = static_cast<const TESObjectCELL*>(cell)->cellData;
                LOG_WARN("Far cells: cell %d, %d is unloaded while in the player's grid (state %d)",
                    at ? static_cast<int>(at->x) : 0, at ? static_cast<int>(at->y) : 0, StateOf(cell));
            }
            reinterpret_cast<void(__thiscall*)(void*, void*)>(g_unloadCell)(data, cell);
        }

        void __fastcall DestroyCellHook(void* cell, void*)
        {
            Forget(cell, "frees");
            reinterpret_cast<void(__thiscall*)(void*)>(g_destroyCell)(cell);
        }

        bool WatchUnloading()
        {
            static const uint8_t kUnload[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08};
            static const uint8_t kDestroy[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
            if (!g_unloadCell)
                HookStart(layout::kDataHandlerDeleteCell, kUnload, sizeof(kUnload),
                    reinterpret_cast<const void*>(&UnloadCellHook), g_unloadCell);
            if (!g_destroyCell)
                HookStart(layout::kCellDestructor, kDestroy, sizeof(kDestroy),
                    reinterpret_cast<const void*>(&DestroyCellHook), g_destroyCell);
            return g_unloadCell && g_destroyCell;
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
        bool InGridArea(int x, int y)
        {
            int cx, cy, half;
            if (!GridAround(cx, cy, half))
                return true;
            return coop::InHostGrid(x, y, cx, cy, half);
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
            void* world;
            explicit HavokHold(void* physics) : world(physics)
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
        void* OutdoorHavok() { return reinterpret_cast<void*(__cdecl*)()>(layout::kOutdoorHavokWorld)(); }
    }

    PlayerElsewhere::PlayerElsewhere() : m_before(g_elsewhereThread.exchange(GetCurrentThreadId())) {}
    PlayerElsewhere::~PlayerElsewhere() { g_elsewhereThread = m_before; }

    bool AttachOutdoorCell(void* cell, int x, int y, void* physics, const char* who, std::string& why)
    {
        void* root = Tes() ? Field<void*>(Tes(), layout::kTesSceneRoot) : nullptr;
        if (!root)
            return why = "no scene root", false;
        bool landLoaded = false;
        CheckFreedPhysics("before attaching an outdoor cell");   // lab only, as below
        {
            HavokHold hold(physics);
            {
                // with our player indoors, the scene's graph is the interior's (the worldspace's is another)
                KeepScenePortalGraph keep(cell, who);
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kCellAttachStart)(cell, root);
            }
            if (StateOf(cell) == 5)
            {
                PlayerElsewhere elsewhere;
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
                LOG_INFO("%s: cell %d, %d land at attach: %s", who, x, y, coop::LandText(land).c_str());
                if (g_loadLand && coop::LandWanted(land))
                {
                    LoadLand(cell);
                    landLoaded = true;
                }
            }
        }
        CheckFreedPhysics("an outdoor cell attached");
#ifdef NVCOOP_LAB
        dev::CheckHalfLoaded("an outdoor cell attached");
#endif
        // after the hold: Havok adds the land's collision to the world only when it is let go
        if (landLoaded)
            LOG_INFO("%s: cell %d, %d land after loading: %s", who, x, y, coop::LandText(LookAtLand(cell)).c_str());
        return true;
    }

    void* OutdoorCell(void* world, int x, int y, bool create) { return CellAt(world, x, y, create); }
    bool IsGridCell(void* cell) { return InGrid(cell); }
    bool TakeCellOutOfBuffer(void* cell) { return TakeOutOfBuffer(cell); }

    int FarCellState(int x, int y)
    {
        void* cell = CellAt(x, y, false);
        return cell ? StateOf(cell) : -1;
    }

    bool IsGridCell(int x, int y) { return InGrid(CellAt(x, y, false)); }
    bool IsOutdoorCellLoaded(uint32_t world, float x, float y)
    {
        TESForm* form = LookupForm(world);
        void* cell = form && form->typeID == kFormType_TESWorldSpace ? CellAt(form,
            static_cast<int>(std::floor(x / 4096.0f)), static_cast<int>(std::floor(y / 4096.0f)), false) : nullptr;
        return cell && StateOf(cell) == 6;
    }

    std::string GridState()
    {
        int cx = 0, cy = 0, half = 0;
        TESObjectREFR* player = Player();
        if (!player || !GridAround(cx, cy, half))
            return "none";
        char text[96];
        std::snprintf(text, sizeof(text), "grid centre=%d,%d half=%d cell=%d,%d", cx, cy, half,
            static_cast<int>(std::floor(player->posX / 4096.0f)), static_cast<int>(std::floor(player->posY / 4096.0f)));
        return text;
    }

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
        if (!indoors && InGridArea(x, y))
            return why = "in the player's grid (the grid's to attach)", false;
        NoCellLoads alone;   // making the cell and building it both use the save game's list
        if (!alone)
            return why = "the game is reading a cell ahead", false;
        void* cell = CellAt(x, y, true);
        if (!cell)
            return why = "no such cell", false;
        int state = StateOf(cell), before = state;
        if (state == 6 || state == 5)
            return why = InGrid(cell) ? "it's one of the player's own grid cells" : "attached already", false;
        if (!AttachOutdoorCell(cell, x, y, OutdoorHavok(), "Far cells", why))
            return false;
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

    bool ForgetUnloadedCells(bool forget)
    {
        LOG_INFO("Far cells: a cell the game unloads is %s (lab)", forget ? "forgotten" : "still taken for ours");
        return g_forgetUnloaded = forget;
    }

    bool GuardCellBuffer(bool guard)
    {
        LOG_INFO("Far cells: the grid's cells %s the cell buffer (lab)", guard ? "are never pushed out of" : "can be pushed out of");
        return g_guardBuffer = guard;
    }

    std::string CellBufferText()
    {
        void** buffer = Tes() ? Field<void**>(Tes(), layout::kTesExteriorBuffer) : nullptr;
        unsigned size = *reinterpret_cast<const unsigned*>(addr::kSettingExteriorCellBuffer + addr::kSettingValue);
        int cx, cy, half;
        if (!buffer || size > 1024 || !GridAround(cx, cy, half))
            return "no buffer, or indoors";
        unsigned front = static_cast<unsigned>((2 * half + 1) * (2 * half + 1)), used = 0, beyond = 0, deepest = 0;
        for (unsigned i = 0; i < size; ++i)
        {
            used += buffer[i] != nullptr;
            if (buffer[i] && InGrid(buffer[i]))
                deepest = i, beyond += i >= front;
        }
        char text[200];
        snprintf(text, sizeof(text), "%u of %u slots used; %u grid cells past the first %u, the last at %u; grid centre "
            "%d, %d; %zu far cells", used, size, beyond, front, deepest, cx, cy, g_ours.size());
        return text;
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

    namespace
    {
        bool g_keepGround = true;

        bool NearFarCell(float x, float y)
        {
            for (int i = -1; i <= 1; ++i)
                for (int j = -1; j <= 1; ++j)
                    if (InFarCell(x + i * 4096.0f, y + j * 4096.0f))
                        return true;
            return false;
        }

        // The fixed bodies (land, buildings, rocks) of our far cells. A body's own position can lie outside the cell it
        // covers (the land's quarters), so those up to a cell away count too; nothing else is loaded out there.
        int FarFixedBodies(void* world, std::vector<void*>& out)
        {
            void* hk = Field<void*>(world, layout::kHavokObject);
            void* island = hk ? Field<void*>(hk, layout::kHkWorldFixedIsland) : nullptr;
            if (!island)
                return 0;
            void* const* bodies = Field<void* const*>(island, layout::kHkIslandBodies);
            int count = Field<int>(island, layout::kHkIslandBodies + 4);
            for (int i = 0; bodies && i < count; ++i)
            {
                if (!bodies[i])
                    continue;
                float x = Field<float>(bodies[i], layout::kHkBodyPosition) * 7.0f;
                float y = Field<float>(bodies[i], layout::kHkBodyPosition + 4) * 7.0f;
                if (NearFarCell(x, y))
                    out.push_back(bodies[i]);
            }
            return count;
        }

        // The physics world covers a limited area around our player and moves along with them. A body outside it is
        // kept at the area's edge, and moving the area moves that edge spot, not the body's real one: afterwards the
        // far land isn't found where it is, and far NPCs fall through it. Alone that never shows, as nothing is loaded
        // that far away. So after each move every fixed body in our far cells is given its real place again, with the
        // game's own call for a body that was moved.
        void KeepGroundUnderFarActors()
        {
            static void* s_world = nullptr;
            static float s_origin[3] = {};
            void* world = reinterpret_cast<void*(__cdecl*)()>(layout::kOutdoorHavokWorld)();
            if (!world)
                return;
            const auto* origin = reinterpret_cast<const float*>(static_cast<const uint8_t*>(world) + layout::kHavokOrigin);
            bool moved = world == s_world && std::memcmp(origin, s_origin, sizeof(s_origin)) != 0;
            s_world = world;
            std::memcpy(s_origin, origin, sizeof(s_origin));
            if (!moved || g_ours.empty() || !g_keepGround)
                return;
            LARGE_INTEGER from, to, rate;
            QueryPerformanceFrequency(&rate);
            QueryPerformanceCounter(&from);
            std::vector<void*> bodies;
            int all = FarFixedBodies(world, bodies);
            for (void* body : bodies)
                reinterpret_cast<void(__cdecl*)(void*)>(layout::kHkBodyRefresh)(body);
            QueryPerformanceCounter(&to);
            LOG_INFO("Far cells: the physics area moved with us (now around %.0f, %.0f): %zu of %d fixed bodies are in far "
                "cells and were put right (%.1f ms)", origin[0] * 7.0f, origin[1] * 7.0f, bodies.size(), all,
                (to.QuadPart - from.QuadPart) * 1000.0 / rate.QuadPart);
        }
    }

    bool KeepFarGround(bool keep)
    {
        g_keepGround = keep;
        LOG_INFO("Far cells: the far ground %s when the physics area moves (lab)", keep ? "put right" : "left as it is");
        return keep;
    }

    void UpdateFarCells(uint32_t now)
    {
        KeepGroundUnderFarActors();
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
        std::vector<std::pair<int, int>> look;
        for (const auto& [at, o] : g_ours)
            look.push_back(at);
        for (const auto& at : look)
        {
            auto it = g_ours.find(at);
            if (it == g_ours.end())   // letting another go made the game unload this one
                continue;
            Ours o = it->second;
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
            else if (InGridArea(at.first, at.second))
            {
                LOG_INFO("Far cells: cell %d, %d is in the player's grid now: the grid's to attach", at.first,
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
        uint32_t g_nextAreaLook = 0;
        int CellOf(float v) { return static_cast<int>(std::floor(v / 4096.0f)); }
    }

    bool InFarCell(float x, float y) { return g_ours.count({CellOf(x), CellOf(y)}) != 0; }
    bool LoadedForFriend(void* cell) { return cell && StateOf(cell) == 6 && (!WorldSpace() || !InGrid(cell)); }

    bool CellsLoadedAround(void* world, float x, float y)
    {
        for (int i = -1; i <= 1; ++i)
            for (int j = -1; j <= 1; ++j)
                if (void* cell = CellAt(world, CellOf(x) + i, CellOf(y) + j, false); !cell || StateOf(cell) != 6)
                    return false;
        return true;
    }

    namespace
    {
        // An actor goes back to its far cell only while that cell is still attached by us, with its land's collision
        // in the physics world; land not ready is loaded first, as at the attach (PR #7). A far interior has no land.
        bool ReadyForPutBack(const coop::Pose& to, std::string& land)
        {
            if (to.space != OutdoorWorldId())
                return land = IsOtherWorld(to.space) ? "another outdoor world" : "an interior",
                    InRunPlace(to.space, to.x, to.y);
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
                HavokHold hold(OutdoorHavok());
                LoadLand(it->second.cell);
            }
            coop::LandState after = LookAtLand(it->second.cell);
            land = coop::LandText(before) + ", loaded first: " + coop::LandText(after);
            LOG_WARN("Far cells: cell %d, %d land wasn't ready for an actor put back there: %s", it->first.first,
                it->first.second, land.c_str());
            return true;
        }
    }

    namespace
    {
        bool LandHeight(void* cell, float x, float y, float& height)
        {
            float at[3] = {x, y, 0};
            __try
            {
                return reinterpret_cast<bool(__thiscall*)(void*, const float*, float*)>(layout::kCellLandHeight)(cell, at,
                    &height);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // the height a ray straight down meets in the outdoor physics world
        bool RayDown(void* world, uint32_t layer, float x, float y, float from, float to, float& hit)
        {
            alignas(16) uint8_t pick[0xB0] = {};
            auto* f = reinterpret_cast<float*>(pick);
            f[0] = f[4] = x / 7.0f;
            f[1] = f[5] = y / 7.0f;
            f[2] = from / 7.0f;
            f[6] = to / 7.0f;
            *reinterpret_cast<uint32_t*>(pick + 0x24) = layer;
            *reinterpret_cast<float*>(pick + 0x40) = 1.0f;
            *reinterpret_cast<int32_t*>(pick + 0x44) = -1;
            *reinterpret_cast<int32_t*>(pick + 0x50) = -1;
            __try
            {
                reinterpret_cast<bool(__thiscall*)(void*, void*)>(layout::kHavokPick)(world, pick);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            float part = *reinterpret_cast<float*>(pick + 0x40);
            hit = from + (to - from) * part;
            return part >= 0 && part < 1;
        }
    }

    std::string LabLandProbe(uint32_t layer)
    {
        void* world = reinterpret_cast<void*(__cdecl*)()>(layout::kOutdoorHavokWorld)();
        if (!world)
            return "no outdoor physics world";
        int cells = 0, holes = 0;
        for (const auto& [at, o] : g_ours)
        {
            int land = 0, other = 0, none = 0;
            std::string map;
            for (int j = 7; j >= 0; --j)
            {
                for (int i = 0; i < 8; ++i)
                {
                    float x = at.first * 4096.0f + 256 + 512 * i, y = at.second * 4096.0f + 256 + 512 * j, z = 0, hit = 0;
                    if (!LandHeight(o.cell, x, y, z))
                        continue;
                    bool met = RayDown(world, layer, x, y, z + 300, z - 300, hit);
                    char c = !met ? '.' : std::fabs(hit - z) < 40 ? '#' : 'o';
                    (c == '.' ? none : c == '#' ? land : other)++;
                    map += c;
                }
                map += ' ';
            }
            ++cells;
            holes += none != 0;
            LOG_INFO("Far cells: probe %d, %d: land %d, other %d, nothing %d; %s; %s", at.first, at.second, land, other, none,
                map.c_str(), coop::LandText(LookAtLand(o.cell)).c_str());
        }
        static std::vector<TESObjectREFR*> actors;
        actors.clear();
        NearbyActors(actors);
        int below = 0;
        for (TESObjectREFR* a : actors)
        {
            coop::Pose p{};
            if (!a || a == Player() || !GetPose(a, p) || p.space != OutdoorWorldId())
                continue;
            auto it = g_ours.find({CellOf(p.x), CellOf(p.y)});
            float z = 0, hit = 0;
            if (it == g_ours.end() || !LandHeight(it->second.cell, p.x, p.y, z))
                continue;
            bool met = RayDown(world, layer, p.x, p.y, z + 60, z - 300, hit);
            // not the game's invisible creature for "nothing spawns here": dead from the start, and nameless
            below += p.z < z - 100 && !(IsDead(a) && !*Name(a));
            BaseProcess* process = static_cast<Actor*>(a)->baseProcess;
            LOG_INFO("Far cells: probe %s (%08X) at %.0f, %.0f, %.0f: %.0f over the land; ground %s (%.0f); process %d%s", Name(a),
                RefId(a), p.x, p.y, p.z, p.z - z, met ? "there" : "MISSING", met ? hit - z : 0.0f,
                process ? static_cast<int>(process->processLevel) : -1, IsDead(a) ? ", dead" : "");
        }
        return std::to_string(cells) + " cells, " + std::to_string(holes) + " with holes; " + std::to_string(below) +
            " NPCs below the land";
    }

    namespace
    {
        // Where the game sets an actor down beside the host, it often is in the air, and its fall begins at that height.
        // Put back to lower land it lands from there, and the damage killed it (Alexander, in 4 of 4 test runs). So for
        // a while after the put-back its fall begins no higher than the spot it was put back to; the move can give it a
        // new controller a few frames later. A fall of its own from that spot still counts.
        constexpr uint64_t kLandsWithinMs = 5000;
        struct Landing { float z; uint64_t until; bool told; };
        std::map<uint32_t, Landing> g_landings;
        bool g_keepFallHeight = true;

        // Moved within one world, an actor with 3D only gets its new position (JIP's MoveToCell); the game puts it into the
        // cell there on its next look at it. It never looks at one whose cell is being let go, like where we arrived
        // before: that actor stayed in the old cell, went with it, and stood still for the friend for minutes (Michelle,
        // 2026-12-23). This is what the game's own MoveTo does after the position.
        void LeaveOldCell(TESObjectREFR* a, uint32_t space)
        {
            void* old = a->parentCell;
            TESForm* world = LookupForm(space);
            if (!old || StateOf(old) == 6 || !world || world->typeID != kFormType_TESWorldSpace ||
                old == CellAt(world, CellOf(a->posX), CellOf(a->posY), false))
                return;
            const uint32_t oldId = a->parentCell->refID;
            const int state = StateOf(old);
            reinterpret_cast<void(__cdecl*)(void*, void*, void*)>(layout::kMoveRefToNewSpace)(a, nullptr, world);
            LOG_INFO("Far cells: %08X was still in cell %08X (state %d), which is not in use any more; moved into %08X", RefId(a),
                oldId, state, a->parentCell ? a->parentCell->refID : 0);
        }

        float* FallStart(TESObjectREFR* a)
        {
            auto* controller = reinterpret_cast<uint8_t*(__thiscall*)(TESObjectREFR*)>(layout::kGetCharController)(a);
            return controller ? reinterpret_cast<float*>(controller + layout::kFallStartHeight) : nullptr;
        }

#ifdef NVCOOP_LAB
        // tests: one actor's fall frame by frame; a line whenever anything but its height changes
        uint32_t g_traced = 0;

        void TraceFall()
        {
            TESObjectREFR* a = g_traced ? LookupRef(g_traced) : nullptr;
            coop::Pose at{};
            float* start = a && IsActor(a) && GetPose(a, at) ? FallStart(a) : nullptr;
            if (!start)
                return;
            auto* controller = reinterpret_cast<uint8_t*>(start) - layout::kFallStartHeight;
            int state = reinterpret_cast<int(__fastcall*)(void*)>(layout::kControllerState)(controller);
            bool landed = reinterpret_cast<bool(__fastcall*)(void*)>(layout::kControllerLanded)(controller);
            float fallen = reinterpret_cast<float(__fastcall*)(void*)>(layout::kControllerFallen)(controller);
            float health = Health(a);
            static void* s_controller; static int s_state; static bool s_landed; static float s_start, s_health;
            if (controller == s_controller && state == s_state && landed == s_landed && *start == s_start
                && health == s_health)
                return;
            s_controller = controller; s_state = state; s_landed = landed; s_start = *start; s_health = health;
            LOG_INFO("Fall of %08X: body %p, state %d, landed %d, z %.0f, began at %.0f, fallen %.0f, health %.0f",
                g_traced, controller, state, landed, at.z, *start, fallen, health);
        }
#endif

        void KeepFallHeights()
        {
#ifdef NVCOOP_LAB
            TraceFall();
#endif
            const uint64_t now = GetTickCount64();
            for (auto it = g_landings.begin(); it != g_landings.end();)
            {
                TESObjectREFR* a = now < it->second.until ? LookupRef(it->first) : nullptr;
                if (!a || !IsActor(a))
                {
                    it = g_landings.erase(it);
                    continue;
                }
                Landing& l = (it++)->second;
                float* start = FallStart(a);
                if (!start || *start == 0 || *start <= l.z)
                    continue;
                if (!l.told)
                    LOG_INFO("Far cells: %s (%08X) was put back in a fall that began %.0f higher; that height doesn't "
                        "count", Name(a), RefId(a), *start - l.z);
                l.told = true;
                *start = l.z;
            }
        }
    }

    bool KeepFallHeight(bool keep) { return g_keepFallHeight = keep; }

#ifdef NVCOOP_LAB
    void TraceFallOf(uint32_t ref) { g_traced = ref; }
#endif

    void KeepFarActorsInPlace(bool farPlaces, const std::vector<uint32_t>& characters)
    {
        KeepFallHeights();
        static std::map<uint32_t, coop::Pose> s_spots;   // actors in far places, where they were last frame
        static std::map<uint32_t, coop::PutBacks> s_tries;
        static std::map<uint32_t, std::vector<coop::Pose>> s_setDown;   // where the game put them next to us before
        if (!farPlaces)
        {
            s_spots.clear();
            s_tries.clear();
            s_setDown.clear();
            return;
        }
        static std::vector<TESObjectREFR*> actors;
        actors.clear();
        NearbyActors(actors);
        // one it set down where we no longer are is unloaded and not in that list any more (Michelle)
        for (const auto& [id, spot] : s_spots)
            if (std::none_of(actors.begin(), actors.end(), [id = id](TESObjectREFR* a) { return a && RefId(a) == id; }))
                if (TESObjectREFR* a = LookupRef(id); a && IsActor(a) && !(a->flags & (layout::kRefDeleted | layout::kRefDisabled)))
                    actors.push_back(a);
        coop::Pose me{};
        if (!GetPose(Player(), me))
            return;
        std::map<uint32_t, coop::Pose> spots;
        for (TESObjectREFR* a : actors)
        {
            coop::Pose at{};
            if (!a || a == Player())
                continue;
            uint32_t id = RefId(a);
            if (!GetPose(a, at))
            {
                // set down where nothing is loaded any more it is in no cell, but its position is that spot
                auto was = s_spots.find(id);
                if (a->parentCell || was == s_spots.end())
                    continue;
                at = {was->second.space, a->posX, a->posY, a->posZ, was->second.heading};
            }
            // a friend's character beside us came with its player: put back, the friend vanished for us (2026-12-21)
            if (std::find(characters.begin(), characters.end(), id) != characters.end())
                continue;
            bool inFar = InRunPlace(at.space, at.x, at.y);
            auto was = s_spots.find(id);
            const bool ontoUs = was != s_spots.end() && coop::JumpedOntoPlayer(was->second, at, inFar, me);
            if (ontoUs || (was != s_spots.end() && s_setDown.count(id) &&
                coop::JumpedOntoOldSpot(was->second, at, inFar, s_setDown[id])))
            {
                if (ontoUs)
                    coop::NoteSetDown(s_setDown[id], at);
                else
                    LOG_INFO("Far cells: the game put %s (%08X) where we arrived before (%.0f, %.0f), not where we are",
                        Name(a), id, at.x, at.y);
                if (!coop::MayPutBack(s_tries[id], GetTickCount()))
                {
                    LOG_WARN("Far cells: the game put %s (%08X) next to us %d times in a row; it stays with us", Name(a), id,
                        coop::kPutBackMost + 1);
                    continue;
                }
                std::string land;
                if (!ReadyForPutBack(was->second, land))
                {
                    LOG_WARN("Far cells: the game put %s (%08X) next to us when we arrived; not put back to %.0f, %.0f "
                        "(%s)", Name(a), id, was->second.x, was->second.y, land.c_str());
                    continue;
                }
                // into its own cell: the game moved it into ours, and set down by position alone it falls through the ground
                CheckFreedPhysics("before an actor is put back in a far cell");
                if (!MoveIntoPlace(a, was->second))
                    Move(a, was->second);
                LeaveOldCell(a, was->second.space);
                CheckFreedPhysics("an actor put back in a far cell");
                if (g_keepFallHeight)
                    g_landings[id] = {was->second.z, GetTickCount64() + kLandsWithinMs, false};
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
        KeepFallHeights();   // those put back just now: they can land before the next frame
    }

    uint32_t OutdoorWorldId()
    {
        void* world = OutdoorWorld();
        return world ? static_cast<TESForm*>(world)->refID : 0;
    }

    bool InRunPlace(uint32_t space, float x, float y)
    {
        return IsFarInterior(space) || InSecondWorld(space, x, y) ||
            (space && space == OutdoorWorldId() && InFarCell(x, y));
    }

    bool InFriendsPlace(const TESObjectREFR* ref)
    {
        const TESObjectREFR* player = Player();
        const TESObjectCELL* cell = ref ? ref->parentCell : nullptr;
        if (!cell || !player || ref == player || cell == player->parentCell)
            return false;
        if (!cell->worldSpace)
            return IsFarInterior(cell->refID);
        if (IsSecondWorldCell(cell))
            return true;
        return !g_ours.empty() && cell->worldSpace->refID == OutdoorWorldId() && InFarCell(ref->posX, ref->posY);
    }

    bool FreeUnusedCell()
    {
        void* tes = Tes();
        const auto* code = reinterpret_cast<const uint8_t*>(layout::kTesClearOldestBufferedCell);
        if (!tes || code[0] != 0x55 || code[1] != 0x8B || code[2] != 0xEC)   // another game version or a plugin's hook
            return false;
        if (!WorldSpace())
        {
            // indoors the game keeps its detached grid cells at the end of the exterior buffer, where this function
            // would take one (+25893A): only while the interior buffer has another cell, which it takes first
            void* const* buffer = Field<void* const*>(tes, layout::kTesInteriorBuffer);
            unsigned size = *reinterpret_cast<const unsigned*>(addr::kSettingInteriorCellBuffer + addr::kSettingValue);
            TESObjectREFR* player = Player();
            bool other = false;
            for (unsigned i = 0; buffer && player && size <= 1024 && i < size; ++i)
                other |= buffer[i] && buffer[i] != player->parentCell && StateOf(buffer[i]) < 5;
            if (!other)
                return false;
        }
        return reinterpret_cast<bool(__thiscall*)(void*)>(layout::kTesClearOldestBufferedCell)(tes);
    }

    namespace
    {
        enum Job { kWhole, kModels, kFaces, kTrees, kStrings };
        Job g_job = kWhole;   // kWhole: these functions do all the game made them do
        bool g_modelsCut = false;
        LONGLONG g_modelsBegan = 0, g_modelsFor = 0, g_jobTicks = 0;

        LONGLONG Ticks()
        {
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            return t.QuadPart;
        }

        template <class Fn>
        void Timed(Fn&& fn)
        {
            LONGLONG start = Ticks();
            fn();
            g_jobTicks += Ticks() - start;
        }

        // In place of the game's calls: only what this part is for
        template <uintptr_t kGame, Job kFor>
        void __cdecl OnlyFor()
        {
            if (g_job == kWhole || g_job == kFor)
                Timed([] { reinterpret_cast<void(__cdecl*)()>(kGame)(); });
        }

        template <uintptr_t kGame>
        void __cdecl WholeOnly(int how)
        {
            if (g_job == kWhole)
                reinterpret_cast<void(__cdecl*)(int)>(kGame)(how);
        }

        template <uintptr_t kGame, Job kFor>
        void __fastcall OnlyForThis(void* self, void*, int how)
        {
            if (kFor == kModels)
                g_modelsBegan = Ticks();
            if (g_job == kWhole || g_job == kFor)
                Timed([=] { reinterpret_cast<void(__thiscall*)(void*, int)>(kGame)(self, how); });
        }

        // The model maps' "is the iterator finished": also when this part's time is up. What is left is found again next
        // time, as the walk starts over
        bool __fastcall ModelMapFinished(void* iterator, void*)
        {
            bool finished = reinterpret_cast<bool(__thiscall*)(void*)>(layout::kModelMapFinished)(iterator);
            if (g_job != kModels || finished || Ticks() - g_modelsBegan < g_modelsFor)
                return finished;
            return g_modelsCut = true;
        }

        struct GameCall
        {
            uintptr_t from, to, target;
            int count;
            void* ours;
        };

        // All of them or none: a call that isn't there means another version, or a plugin's hook
        bool TakeFreeingCalls()
        {
            static int s_taken = -1;
            if (s_taken >= 0)
                return s_taken == 1;
            s_taken = 0;
            const GameCall calls[] = {
                {layout::kMemoryFreeBegin, layout::kMemoryFreeEnd, layout::kMenusReleaseTextures, 1,
                    reinterpret_cast<void*>(&OnlyFor<layout::kMenusReleaseTextures, kWhole>)},
                {layout::kMemoryFreeEnd, layout::kFreeUnusedModels, layout::kStringsFreeUnused, 1,
                    reinterpret_cast<void*>(&OnlyFor<layout::kStringsFreeUnused, kStrings>)},
                {layout::kMemoryFreeEnd, layout::kFreeUnusedModels, layout::kPoolsFreeUnusedPages, 1,
                    reinterpret_cast<void*>(&OnlyFor<layout::kPoolsFreeUnusedPages, kWhole>)},
                {layout::kFreeUnusedModels, layout::kFreeUnusedModels + 0x100, layout::kGarbageCollectorClearAll, 1,
                    reinterpret_cast<void*>(&WholeOnly<layout::kGarbageCollectorClearAll>)},
                {layout::kFreeUnusedModels, layout::kFreeUnusedModels + 0x100, layout::kObjectGarbageClearAll, 1,
                    reinterpret_cast<void*>(&WholeOnly<layout::kObjectGarbageClearAll>)},
                {layout::kFreeUnusedModels, layout::kFreeUnusedModels + 0x100, layout::kFacesClearModels, 1,
                    reinterpret_cast<void*>(&OnlyFor<layout::kFacesClearModels, kFaces>)},
                {layout::kFreeUnusedModels, layout::kFreeUnusedModels + 0x100, layout::kFacesClearTextures, 1,
                    reinterpret_cast<void*>(&OnlyFor<layout::kFacesClearTextures, kFaces>)},
                {layout::kFreeUnusedModels, layout::kFreeUnusedModels + 0x100, layout::kClearUnusedModels, 1,
                    reinterpret_cast<void*>(&OnlyForThis<layout::kClearUnusedModels, kModels>)},
                {layout::kFreeUnusedModels, layout::kFreeUnusedModels + 0x100, layout::kTesPurgeUnusedTextures, 1,
                    reinterpret_cast<void*>(&OnlyForThis<layout::kTesPurgeUnusedTextures, kTrees>)},
                {layout::kClearUnusedModels, layout::kClearUnusedModelsEnd, layout::kModelMapFinished, 2,
                    reinterpret_cast<void*>(&ModelMapFinished)},
            };
            std::vector<std::pair<uint8_t*, void*>> sites;
            for (const GameCall& c : calls)
            {
                int found = 0;
                for (uintptr_t at = c.from; at + 5 <= c.to; ++at)
                {
                    auto* p = reinterpret_cast<uint8_t*>(at);
                    if (p[0] == 0xCC && p[1] == 0xCC && p[2] == 0xCC)
                        break;   // the function's end padding
                    int32_t rel;
                    std::memcpy(&rel, p + 1, 4);
                    if (p[0] != 0xE8 || at + 5 + rel != c.target)
                        continue;
                    ++found;
                    sites.push_back({p, c.ours});
                }
                if (found != c.count)
                {
                    LOG_WARN("Far areas: unused models are unloaded all at once: %d calls of %08X found, not %d", found,
                        static_cast<uint32_t>(c.target), c.count);
                    return false;
                }
            }
            for (auto [p, ours] : sites)
            {
                DWORD old;
                if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
                {
                    LOG_WARN("Far areas: unused models are unloaded all at once: %p can't be changed", p);
                    return false;   // those already taken do as the game does in one part
                }
                int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(ours) - (reinterpret_cast<uintptr_t>(p) + 5));
                std::memcpy(p + 1, &rel, 4);
                VirtualProtect(p, 5, old, &old);
                FlushInstructionCache(GetCurrentProcess(), p, 5);
            }
            s_taken = 1;
            return true;
        }
    }

    ModelPart FreeModelsPart(double budgetMs)
    {
        static Job s_next = kModels;
        static const char* const kNames[] = {"all", "models", "faces", "trees", "strings"};
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        const double toMs = 1000.0 / f.QuadPart;
        g_job = TakeFreeingCalls() ? s_next : kWhole;
        g_modelsCut = false;
        g_jobTicks = 0;
        LONGLONG began = Ticks();
        g_modelsFor = static_cast<LONGLONG>(budgetMs / toMs);
        ModelPart p;
        p.what = kNames[g_job];
        p.done = FreeUnused(Unused::Models);
        p.ms = (Ticks() - began) * toMs;
        p.jobMs = g_jobTicks * toMs;
        if (g_job != kWhole && p.done)
        {
            if (!g_modelsCut)
                s_next = g_job == kStrings ? kModels : static_cast<Job>(g_job + 1);
            p.more = s_next != kModels || g_modelsCut;
        }
        g_job = kWhole;
        return p;
    }

    bool FreeUnused(Unused what)
    {
        void* tes = Tes();
        for (uintptr_t f : {layout::kMemoryFreeBegin, layout::kMemoryFreeEnd, layout::kFreeUnusedModels,
                 layout::kTesPurgeUnusedTextures})
            if (std::memcmp(reinterpret_cast<const void*>(f), "\x55\x8B\xEC", 3) != 0 &&   // another version, or hooked
                !(f == layout::kTesPurgeUnusedTextures && TexturePurgeGuarded()))         // by us (purge_guard.cpp)
                return false;
        if (!tes)
            return false;
        alignas(8) uint8_t state[16] = {};
        reinterpret_cast<void(__cdecl*)(void*, int, int, int)>(layout::kMemoryFreeBegin)(state, 1, 1, 1);
        if (what == Unused::Textures)
            reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kTesPurgeUnusedTextures)(tes, true);
        else
            reinterpret_cast<void(__cdecl*)(int)>(layout::kFreeUnusedModels)(state[5]);
        reinterpret_cast<void(__cdecl*)(void*)>(layout::kMemoryFreeEnd)(state);
        return true;
    }

    bool UpdateFarArea(bool hosting, const std::vector<coop::FriendCell>& friends, coop::Room room, uint32_t now)
    {
        static bool s_refused = false;
        if (static_cast<int32_t>(now - g_nextAreaLook) < 0)
            return !s_refused;
        s_refused = false;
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
            return true;
        }
        coop::FarPlan plan = coop::PlanFarCells(g_area, friends, cx, cy, half, room);
        for (auto [x, y] : plan.detach)
        {
            std::string why;
            DetachFarCell(x, y, why);
            g_area.erase({x, y});
            LOG_DEBUG("Far cells: let go of cell %d, %d (no friend near it, or in our grid)", x, y);
        }
        for (auto [x, y] : plan.attach)
        {
            NoCellLoads alone;
            if (!alone)
            {
                g_nextAreaLook = now + 50;
                break;
            }
            std::string why;
            if (AttachFarCell(x, y, why))
            {
                g_area.insert({x, y});
                LOG_INFO("Far cells: cell %d, %d attached around a friend (%zu now)", x, y, g_area.size());
                for (const coop::FriendCell& f : friends)   // the cells next to a friend first of all
                    if (std::abs(x - f.x) <= coop::kFarAreaRadius && std::abs(y - f.y) <= coop::kFarAreaRadius)
                        g_nextAreaLook = now + 250;
            }
            else
            {
                LOG_WARN("Far cells: cell %d, %d around a friend not attached: %s", x, y, why.c_str());
                g_nextAreaLook = now + 5000;
            }
        }
        s_refused = plan.memoryFull;
        return !s_refused;
    }

    namespace
    {
        void __fastcall FillSlotHook(void* tes, void*, uint32_t gridX, uint32_t gridY, int cellX, int cellY)
        {
            EnteringWorld(Field<void*>(tes, layout::kTesWorldSpace));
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

        // Placed water. A cell attached with its 3D built but not in the exterior buffer has its water added to the
        // game's water list again; the game removes it once when the cell is unloaded, and ResetAllMultiBoundNodes then
        // reads the 3D of a reference that has none (+477A3A). Our cells go to the player's grid that way. So a water
        // reference already listed is taken out before the game adds it
        void* g_water = nullptr;   // the game's water system, seen when it adds water
        long g_waterTwice = 0;

        struct WaterCount
        {
            int listed = 0, no3D = 0, twice = 0;
        };

        // this reference's entries, or all of them (ref null: how many are listed, have no 3D, or are listed again)
        WaterCount CountWater(void* water, const void* ref)
        {
            WaterCount n;
            __try
            {
                int guard = 0;
                for (void* s = Field<void*>(water, layout::kWaterSurfaces); s && guard < 4000; s = Field<void*>(s, 0))
                {
                    void* surface = Field<void*>(s, 8);
                    void* first = surface ? Field<void*>(surface, layout::kWaterSurfaceRefs) : nullptr;
                    for (void* r = first; r && guard < 4000; r = Field<void*>(r, 0), ++guard)
                    {
                        void* one = Field<void*>(r, 8);
                        if (!one || (ref && one != ref))
                            continue;
                        ++n.listed;
                        if (ref)
                            continue;
                        if (!Is3DLoaded(static_cast<TESObjectREFR*>(one)))
                            ++n.no3D;
                        for (void* e = first; e && e != r; e = Field<void*>(e, 0))
                            if (Field<void*>(e, 8) == one)
                            {
                                ++n.twice;
                                break;
                            }
                    }
                    ++guard;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                n.listed = -1;
            }
            return n;
        }

        void __fastcall AddWaterHook(void* water, void*, void* ref)
        {
            g_water = water;
            const uint32_t id = static_cast<TESForm*>(ref)->refID;
            const int listed = CountWater(water, ref).listed;
            for (int left = listed; left > 0; --left)
                reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kWaterRemovePlaced)(water, ref);
            if (listed != 0)
            {
                long n = InterlockedIncrement(&g_waterTwice);
                const int still = CountWater(water, ref).listed;
                if (still != 0)
                    LOG_WARN("Far cells: water %08X was listed already and could not be taken out (%d, now %d; -1: list not readable)",
                        id, listed, still);
                else if (n <= 3 || n % 100 == 0)
                    LOG_INFO("Far cells: water %08X was listed already; taken out before the game adds it again (%ld times)", id, n);
            }
            reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kWaterAddPlaced)(water, ref);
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
                {layout::kCellAttachReference3D, layout::kCellAttachReference3D + 0x1000, layout::kWaterAddPlaced,
                    reinterpret_cast<void*>(&AddWaterHook)},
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
                LOG_INFO("Far cells: %d calls guarded in %08X", found, static_cast<uint32_t>(g.from));
                if (found == 0)
                    LOG_WARN("Far cells: no call to guard found in %08X (another plugin changed it?)",
                        static_cast<uint32_t>(g.from));
                patched += found;
            }
            return patched;
        }
    }

    std::string WaterText()
    {
        if (!g_water)
            return "water none";
        WaterCount n = CountWater(g_water, nullptr);
        return "water listed=" + std::to_string(n.listed) + " no3d=" + std::to_string(n.no3D) + " twice=" +
            std::to_string(n.twice) + " taken_out=" + std::to_string(g_waterTwice);
    }

    bool InstallFarCellGuard()
    {
        if (g_fillSlot)
            return true;
        if (!WatchUnloading())
        {
            LOG_ERROR("Far cells: the game's unloading of cells isn't as expected; no far cells");
            return false;
        }
        if (!g_addToBuffer && !GuardBuffer())
        {
            LOG_ERROR("Far cells: the game's cell buffer isn't as expected; no far cells");
            return false;
        }
        if (!GuardScriptsWithoutUs())
            LOG_WARN("Far cells: the game's script blocks aren't as expected; scripts may take our player to be where only a "
                "friend is");
        LOG_INFO("Far cells: %d calls guarded against missing land and water listed twice", GuardLandPasses());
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
