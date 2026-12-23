// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "log.h"
#include "dev/mem_map.h"

#include "dev/video_watch.h"
#include "game/addresses.h"

#include "nvse/GameForms.h"
#include "nvse/NiTypes.h"

#include <windows.h>
#include <d3d9.h>
#include <psapi.h>

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <map>
#include <vector>

namespace dev
{
    namespace
    {
        struct Space
        {
            size_t freeBytes = 0, reserved = 0, priv = 0, mapped = 0, image = 0;
            size_t largest[3] = {};
            size_t freeUnder1Mb = 0;   // free, but in pieces too small for a texture or a heap block
            unsigned regions = 0;
        };

        Space Walk()
        {
            Space s;
            MEMORY_BASIC_INFORMATION m{};
            for (uintptr_t at = 0x10000; VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof(m)) == sizeof(m);)
            {
                ++s.regions;
                if (m.State == MEM_FREE)
                {
                    s.freeBytes += m.RegionSize;
                    if (m.RegionSize < (1u << 20))
                        s.freeUnder1Mb += m.RegionSize;
                    size_t r = m.RegionSize;
                    for (size_t& l : s.largest)
                        if (r > l)
                        {
                            size_t t = l;
                            l = r;
                            r = t;
                        }
                }
                else if (m.State == MEM_RESERVE)
                    s.reserved += m.RegionSize;
                else if (m.Type == MEM_PRIVATE)
                    s.priv += m.RegionSize;
                else if (m.Type == MEM_MAPPED)
                    s.mapped += m.RegionSize;
                else
                    s.image += m.RegionSize;
                uintptr_t next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
                if (next <= at)
                    break;
                at = next;
            }
            return s;
        }

        size_t LevelBytes(const D3DSURFACE_DESC& d)
        {
            size_t w = d.Width, h = d.Height;
            size_t blocks = ((w + 3) / 4) * ((h + 3) / 4);
            switch (d.Format)
            {
            case D3DFMT_DXT1:
                return blocks * 8;
            case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
                return blocks * 16;
            case D3DFMT_A8: case D3DFMT_L8:
                return w * h;
            case D3DFMT_R5G6B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_V8U8:
                return w * h * 2;
            default:
                return w * h * 4;
            }
        }

        // BSTexturePalette: seven maps of 713 buckets; an item is the texture, its file, the next item
        constexpr uintptr_t kTextureMaps = game::addr::kTextureSizes;
        constexpr uint32_t kTextureMapSize = 0xB28, kTextureBuckets = 713, kTextureMapCount = 7;
        constexpr uint32_t kTextureRefs = 0x04, kTextureData = 0x24, kTextureD3D = 0x64;

        void Textures(size_t& bytes, unsigned& count, unsigned& unused, size_t& unusedBytes)
        {
            __try
            {
                auto* maps = *reinterpret_cast<uint8_t**>(kTextureMaps);
                for (uint32_t m = 0; maps && m < kTextureMapCount; ++m)
                    for (uint32_t b = 0; b < kTextureBuckets; ++b)
                        for (void** item = reinterpret_cast<void***>(maps + m * kTextureMapSize)[b]; item;
                             item = static_cast<void**>(item[2]))
                        {
                            auto* texture = static_cast<uint8_t*>(item[0]);
                            auto* data = texture ? *reinterpret_cast<uint8_t**>(texture + kTextureData) : nullptr;
                            auto* d3d = data ? *reinterpret_cast<IDirect3DBaseTexture9**>(data + kTextureD3D) : nullptr;
                            if (!d3d)
                                continue;
                            size_t size = 0;
                            D3DRESOURCETYPE type = d3d->GetType();
                            for (DWORD l = 0, n = d3d->GetLevelCount(); l < n; ++l)
                            {
                                D3DSURFACE_DESC d{};
                                if (type == D3DRTYPE_TEXTURE)
                                    static_cast<IDirect3DTexture9*>(d3d)->GetLevelDesc(l, &d);
                                else if (type == D3DRTYPE_CUBETEXTURE)
                                    static_cast<IDirect3DCubeTexture9*>(d3d)->GetLevelDesc(l, &d);
                                size += LevelBytes(d) * (type == D3DRTYPE_CUBETEXTURE ? 6 : 1);
                            }
                            ++count;
                            bytes += size;
                            if (*reinterpret_cast<uint32_t*>(texture + kTextureRefs) <= 1)
                            {
                                ++unused;
                                unusedBytes += size;
                            }
                        }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                count = 0;   // a loading thread changed the list under us: this look doesn't count
            }
        }

        void Buffer(uint32_t offset, uintptr_t sizeSetting, unsigned& held, unsigned& attached)
        {
            auto* tes = *reinterpret_cast<uint8_t**>(game::layout::kTesSingleton);
            void** cells = tes ? *reinterpret_cast<void***>(tes + offset) : nullptr;
            unsigned size = *reinterpret_cast<const unsigned*>(sizeSetting + game::addr::kSettingValue);
            for (unsigned i = 0; cells && size <= 1024 && i < size; ++i)
                if (cells[i])
                {
                    ++held;
                    attached += reinterpret_cast<int(__thiscall*)(void*)>(game::layout::kCellState)(cells[i]) == 6;
                }
        }
    }

    std::string MemoryText()
    {
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        Space s = Walk();
        QueryPerformanceCounter(&b);
        size_t bytes = 0, unusedBytes = 0;
        unsigned count = 0, unused = 0, ext = 0, extAttached = 0, in = 0, inAttached = 0;
        Textures(bytes, count, unused, unusedBytes);
        Buffer(game::layout::kTesExteriorBuffer, game::addr::kSettingExteriorCellBuffer, ext, extAttached);
        Buffer(0x38, 0x011C3E38, in, inAttached);
        PROCESS_MEMORY_COUNTERS_EX p{};
        p.cb = sizeof(p);
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&p), sizeof(p));
        auto mb = [](size_t v) { return v / 1048576.0; };
        char out[640];
        std::snprintf(out, sizeof(out), "mem free=%.1f largest=%.1f second=%.1f third=%.1f small=%.1f reserved=%.1f "
            "private=%.1f mapped=%.1f image=%.1f regions=%u walkms=%.2f commit=%.1f textures=%u texmb=%.1f texunused=%u "
            "texunusedmb=%.1f ext=%u extattached=%u int=%u intattached=%u", mb(s.freeBytes), mb(s.largest[0]),
            mb(s.largest[1]), mb(s.largest[2]), mb(s.freeUnder1Mb), mb(s.reserved), mb(s.priv), mb(s.mapped), mb(s.image),
            s.regions, (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart, mb(p.PrivateUsage), count, mb(bytes), unused,
            mb(unusedBytes), ext, extAttached, in, inAttached);
        return out;
    }

    namespace
    {
        // forms by type, and how many have an ID given while playing (FFxxxxxx); false: the list changed under us
        bool CountForms(unsigned (&byType)[256], unsigned& all, unsigned& made)
        {
            __try
            {
                auto* map = *reinterpret_cast<NiTPointerMap<TESForm>**>(game::addr::kFormMap);
                for (UInt32 b = 0; map && b < map->m_numBuckets; ++b)
                    for (auto* e = map->m_buckets[b]; e; e = e->next)
                        if (e->data)
                        {
                            ++byType[e->data->typeID];
                            ++all;
                            made += (e->key >> 24) == 0xFF;
                        }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }
    }

    std::string CountsText()
    {
        char one[96];
        std::string out = "counts";
        auto add = [&](const char* format, auto... v) { std::snprintf(one, sizeof(one), format, v...), out += one; };

        unsigned byType[256] = {}, all = 0, made = 0;
        if (CountForms(byType, all, made))
        {
            add(" forms=%u made=%u", all, made);
            for (unsigned t = 0; t < 256; ++t)
                if (byType[t])
                    add(" form%02X=%u", t, byType[t]);
        }

        HANDLE heaps[128];
        DWORD n = std::min<DWORD>(GetProcessHeaps(128, heaps), 128);
        size_t used = 0, committed = 0;
        for (DWORD i = 0; i < n; ++i)
        {
            HEAP_SUMMARY h{};
            h.cb = sizeof(h);
            if (!HeapSummary(heaps[i], 0, &h))
                continue;
            used += h.cbAllocated;
            committed += h.cbCommitted;
            if (h.cbCommitted >= (1u << 20))
                add(" heap%08X=%u", static_cast<unsigned>(reinterpret_cast<uintptr_t>(heaps[i])),
                    static_cast<unsigned>(h.cbAllocated >> 10));
        }
        add(" heaps=%u heapskb=%u heapscommittedkb=%u", n, static_cast<unsigned>(used >> 10), static_cast<unsigned>(committed >> 10));

        std::map<uintptr_t, std::pair<size_t, size_t>> bases;   // allocation: in use, whole
        MEMORY_BASIC_INFORMATION m{};
        for (uintptr_t at = 0x10000; VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof(m)) == sizeof(m);)
        {
            if (m.State != MEM_FREE && m.Type == MEM_PRIVATE)
            {
                auto& b = bases[reinterpret_cast<uintptr_t>(m.AllocationBase)];
                b.first += m.State == MEM_COMMIT ? m.RegionSize : 0;
                b.second += m.RegionSize;
            }
            uintptr_t next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
            if (next <= at)
                break;
            at = next;
        }
        // all of them by size (up to 64 KB, 256 KB, 1 MB, 4 MB, 16 MB, more): how many and KB in use; the big ones by address
        unsigned count[6] = {}, kb[6] = {};
        for (const auto& [base, size] : bases)
        {
            int c = 0;
            for (size_t top = 64u << 10; c < 5 && size.second > top; top <<= 2)
                ++c;
            ++count[c];
            kb[c] += static_cast<unsigned>(size.first >> 10);
            if (size.second >= (4u << 20))
                add(" at%08X=%u", static_cast<unsigned>(base), static_cast<unsigned>(size.first >> 10));
        }
        for (int c = 0; c < 6; ++c)
            add(" blocks%d=%u blocks%dkb=%u", c, count[c], c, kb[c]);
        return out;
    }

    std::string Purge(const std::string& what)
    {
        // MemoryLevelManager: BeginMemoryFree (pauses the loading threads, locks the renderer), the work, EndMemoryFree
        using BeginFn = void(__cdecl*)(void*, int, int, int);
        using ReleasedFn = void(__cdecl*)(int);
        using EndFn = void(__cdecl*)(void*);
        void* tes = *reinterpret_cast<void**>(game::layout::kTesSingleton);
        if (!tes || (what != "textures" && what != "models" && what != "cells"))
            return "labpurge textures | models | cells";
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        alignas(8) uint8_t data[16] = {};
        reinterpret_cast<BeginFn>(0x00878160)(data, 1, 1, 1);
        if (what == "cells")
            reinterpret_cast<void(__thiscall*)(void*, int, int)>(0x004539A0)(tes, 1, 0);
        if (what == "textures")
            reinterpret_cast<void(__thiscall*)(void*, bool)>(0x00452490)(tes, true);
        else
            reinterpret_cast<ReleasedFn>(0x00878250)(data[5]);
        reinterpret_cast<EndFn>(0x00878200)(data);
        QueryPerformanceCounter(&b);
        char out[80];
        std::snprintf(out, sizeof(out), "purged %s in %.1f ms", what.c_str(), (b.QuadPart - a.QuadPart) * 1000.0 /
            f.QuadPart);
        return out;
    }

    namespace
    {
        // The renderer's device answers "lost", then "ready for a reset", as it does after an alt-tab out of full
        // screen, so the game takes its own road back (NiDX9Renderer: lost callbacks, then Reset and restore)
        using LevelFn = HRESULT(__stdcall*)(IDirect3DDevice9*);
        using ResetFn = HRESULT(__stdcall*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
        LevelFn g_level = nullptr;
        ResetFn g_reset = nullptr;
        int g_reallyLost = 0, g_refusals = 0, g_lostAnswers = 0, g_resets = 0, g_resetsFailed = 0;
        bool g_needsReset = false;
        HRESULT g_lastReset = S_OK;

        HRESULT __stdcall LevelHook(IDirect3DDevice9* d)
        {
            if (g_lostAnswers > 0)
            {
                --g_lostAnswers;
                return D3DERR_DEVICELOST;
            }
            if (g_needsReset)
                return D3DERR_DEVICENOTRESET;
            HRESULT hr = g_level(d);
            if (FAILED(hr))
                ++g_reallyLost;
            return hr;
        }

        HRESULT __stdcall ResetHook(IDirect3DDevice9* d, D3DPRESENT_PARAMETERS* p)
        {
            if (g_refusals > 0)   // as while the PC is locked
            {
                --g_refusals;
                return D3DERR_DEVICELOST;
            }
            HRESULT hr = g_reset(d, p);
            ++g_resets;
            g_lastReset = hr;
            g_needsReset = FAILED(hr);
            if (FAILED(hr) && ++g_resetsFailed <= 3)
                LogVideoMemoryLeft();
            return hr;
        }

        void Swap(void** slot, void* with, void** before)
        {
            DWORD old = 0;
            *before = *slot;
            VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old);
            *slot = with;
            VirtualProtect(slot, sizeof(void*), old, &old);
        }
    }

    std::string LoseDevice(bool lose)
    {
        uint8_t* renderer = *reinterpret_cast<uint8_t**>(0x011C73B4);   // NiDX9Renderer
        IDirect3DDevice9* device = renderer ? *reinterpret_cast<IDirect3DDevice9**>(renderer + 0x288) : nullptr;
        if (!device)
            return "no device";
        if (void** table = *reinterpret_cast<void***>(device); !g_level)
        {
            Swap(table + 3, reinterpret_cast<void*>(&LevelHook), reinterpret_cast<void**>(&g_level));
            Swap(table + 16, reinterpret_cast<void*>(&ResetHook), reinterpret_cast<void**>(&g_reset));
        }
        if (lose)
        {
            g_lostAnswers = 20;
            g_refusals = 5;
            g_needsReset = true;
        }
        IDirect3DDevice9Ex* ex = nullptr;
        bool isEx = SUCCEEDED(device->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&ex)));
        if (ex)
            ex->Release();
        D3DPRESENT_PARAMETERS shown{};
        shown.Windowed = -1;
        IDirect3DSwapChain9* chain = nullptr;
        if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain)
        {
            chain->GetPresentParameters(&shown);
            chain->Release();
        }
        DWORD front = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &front);
        char out[240];
        std::snprintf(out, sizeof(out), "device ex=%d really=%d waiting=%d resets=%d failed=%d last=%08lX texmem=%u windowed=%d "
            "size=%ux%u front=%d", isEx, g_reallyLost, g_needsReset, g_resets, g_resetsFailed, static_cast<unsigned long>(g_lastReset),
            device->GetAvailableTextureMem() >> 20, shown.Windowed, shown.BackBufferWidth, shown.BackBufferHeight,
            front == GetCurrentProcessId());
        return out;
    }

    std::string HoldMemory(unsigned mb)
    {
        static void* s_held[512] = {};
        static unsigned s_count = 0;
        constexpr unsigned kBlockMb = 8;
        while (s_count > mb / kBlockMb)
            VirtualFree(s_held[--s_count], 0, MEM_RELEASE);
        while (s_count < mb / kBlockMb && s_count < 512)
        {
            void* p = VirtualAlloc(nullptr, kBlockMb << 20, MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN, PAGE_NOACCESS);
            if (!p)
                break;
            s_held[s_count++] = p;
        }
        return "holding " + std::to_string(s_count * kBlockMb) + " MB";
    }
}
