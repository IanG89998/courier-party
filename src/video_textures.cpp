// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "video_textures.h"

#include "display.h"
#include "game/device_back.h"
#include "log.h"

#include <atomic>
#include <d3d9.h>
#include <dxgi1_4.h>

namespace video_textures
{
    namespace
    {
        constexpr UINT kDefault = static_cast<UINT>(-1);   // D3DX_DEFAULT: size, mip levels and filters from the file
        constexpr const char* kDll = "d3dx9_38.dll";
        constexpr const char* kMake = "D3DXCreateTextureFromFileInMemory";

        using Texture2d = HRESULT(WINAPI*)(IDirect3DDevice9*, const void*, UINT, IDirect3DTexture9**);
        using Texture2dEx = HRESULT(WINAPI*)(IDirect3DDevice9*, const void*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT,
            D3DPOOL, DWORD, DWORD, D3DCOLOR, void*, PALETTEENTRY*, IDirect3DTexture9**);

        Texture2d g_flat = nullptr;
        Texture2dEx g_flatEx = nullptr;
        std::atomic<unsigned> g_made{0}, g_asBefore{0};

        coop::VideoTextures g_setting = coop::VideoTextures::Auto;
        bool g_borderless = false;
        std::atomic<bool> g_room{true};
        std::atomic<unsigned> g_mayUseMb{0}, g_usedMb{0}, g_pretendMb{0};
        D3DADAPTER_IDENTIFIER9 g_card{};

        IDXGIAdapter3* FindCard()
        {
            HMODULE dll = LoadLibraryA("dxgi.dll");
            auto make = dll ? reinterpret_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(dll, "CreateDXGIFactory1")) :
                nullptr;
            IDXGIFactory1* factory = nullptr;
            if (!make || FAILED(make(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
                return nullptr;
            IDXGIAdapter3* found = nullptr;
            IDXGIAdapter1* one = nullptr;
            for (UINT i = 0; !found && factory->EnumAdapters1(i, &one) == S_OK; ++i)
            {
                DXGI_ADAPTER_DESC1 d{};
                if (SUCCEEDED(one->GetDesc1(&d)) && d.VendorId == g_card.VendorId && d.DeviceId == g_card.DeviceId)
                    one->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&found));
                one->Release();
            }
            factory->Release();
            return found;
        }

        // How much of the graphics card's memory Windows lets us have, and how much we use, once a second
        DWORD WINAPI WatchCard(void*)
        {
            IDXGIAdapter3* card = FindCard();
            if (!card)
            {
                // It may be a small one: only a player who asked for it gets it unwatched
                g_room = g_setting == coop::VideoTextures::On;
                LOG_WARN("Textures: can't tell how much of the graphics card's memory is free: %s", g_room ?
                    "still in video memory only, as VideoTextures=1 says" : "new ones are kept the game's own way");
                return 0;
            }
            coop::VideoRoom room;
            for (bool first = true;; first = false, Sleep(1000))
            {
                DXGI_QUERY_VIDEO_MEMORY_INFO m{};
                if (FAILED(card->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &m)))
                    continue;
                g_mayUseMb = g_pretendMb ? g_pretendMb.load() : static_cast<unsigned>(m.Budget >> 20);
                g_usedMb = static_cast<unsigned>(m.CurrentUsage >> 20);
                bool before = g_room;
                g_room = room.Look(g_mayUseMb, g_usedMb);
                if (first || g_room != before)
                    LOG_INFO("Textures: our game uses %u of the %u MB it may have on the graphics card: %s", g_usedMb.load(),
                        g_mayUseMb.load(), g_room ? "new ones in video memory only" :
                        "short of it, so new ones are kept the game's own way until there is room");
            }
        }

        // Only what the device says counts: a window was asked for, but it may be full screen all the same
        bool Wanted(IDirect3DDevice9* device)
        {
            static std::atomic<IDirect3DDevice9*> s_device{nullptr};
            static std::atomic<bool> s_wanted{false}, s_watching{false};
            if (s_device != device)
            {
                D3DPRESENT_PARAMETERS shown{};
                IDirect3DSwapChain9* chain = nullptr;
                if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain)
                {
                    chain->GetPresentParameters(&shown);
                    chain->Release();
                }
                s_wanted = coop::KeepInVideoMemory(g_setting, g_borderless, shown.Windowed != FALSE);
                s_device = device;
                LOG_INFO("Textures: %s (%s; VideoTextures=0 or 1 in NVCoop.ini decides it for good)", s_wanted ?
                    "in video memory only" : "as the game has them", shown.Windowed ? "in a window" : "in full screen");
                if (s_wanted && !s_watching.exchange(true))
                {
                    D3DDEVICE_CREATION_PARAMETERS made{};
                    IDirect3D9* d3d = nullptr;
                    if (SUCCEEDED(device->GetCreationParameters(&made)) && SUCCEEDED(device->GetDirect3D(&d3d)) && d3d)
                    {
                        d3d->GetAdapterIdentifier(made.AdapterOrdinal, 0, &g_card);
                        d3d->Release();
                    }
                    if (HANDLE t = CreateThread(nullptr, 128 * 1024, WatchCard, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION,
                            nullptr))
                        CloseHandle(t);
                }
            }
            return s_wanted && g_room;
        }

        HRESULT WINAPI Flat(IDirect3DDevice9* device, const void* file, UINT size, IDirect3DTexture9** out)
        {
            // only those that can be made again when Windows takes the graphics device away
            if (game::TextureComesBack() && Wanted(device) && SUCCEEDED(g_flatEx(device, file, size, kDefault, kDefault,
                    kDefault, 0, D3DFMT_UNKNOWN, D3DPOOL_DEFAULT, kDefault, kDefault, 0, nullptr, nullptr, out)))
                return ++g_made, S_OK;
            return ++g_asBefore, g_flat(device, file, size, out);   // no room, or a file DirectX won't put there
        }
    }

    void PretendCard(unsigned mb) { g_pretendMb = mb; }

    void Install(coop::VideoTextures setting, bool borderless)
    {
        if (!coop::KeepInVideoMemory(setting, borderless, true))
            return LOG_INFO("Textures: as the game has them (not in this mod's borderless window)");
        g_setting = setting;
        g_borderless = borderless;
        HMODULE dll = GetModuleHandleA(kDll);
        if (!dll)
            return LOG_WARN("Textures: %s isn't loaded; textures left as they are", kDll);
        g_flatEx = reinterpret_cast<Texture2dEx>(GetProcAddress(dll, "D3DXCreateTextureFromFileInMemoryEx"));
        g_flat = reinterpret_cast<Texture2d>(GetProcAddress(dll, kMake));   // set before the game can call ours
        if (!g_flatEx || !g_flat || !display::PatchImport(kDll, kMake, reinterpret_cast<void*>(Flat)))
            LOG_WARN("Textures: %s left as it is (another mod has it?)", kMake);
    }

    std::string Describe()
    {
        return std::to_string(g_made) + " textures in video memory only, " + std::to_string(g_asBefore) + " as before; card used=" +
            std::to_string(g_usedMb) + " may=" + std::to_string(g_mayUseMb) + " room=" + std::to_string(g_room);
    }
}
