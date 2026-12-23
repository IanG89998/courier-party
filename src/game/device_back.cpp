// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/device_back.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <d3d9.h>

// Windows can take the graphics device away: the PC is locked, the display sleeps, the driver starts again, or an alt-tab
// out of full screen. DirectX gives it back (Reset) only when nothing in video memory is left and no query either.
// The game lets go of its own things for that (NiDX9Renderer's recreate), but not of its occlusion queries, those of the
// sun's glare for one: so every Reset is refused and the picture never comes back, without this mod too. This
// lets go of the queries and of the textures video_textures.cpp keeps in video memory only, and makes them again after.
namespace game
{
    namespace
    {
        struct Prefs { int layout, alpha, mips; };   // NiTexture::FormatPrefs
        using Load = bool(__thiscall*)(void* data, const char* name, void* renderer, const Prefs&, void* file);
        using Recreate = bool(__thiscall*)(void* renderer);
        using MakeQuery = void*(__thiscall*)(void* query);
        using EndQuery = void(__thiscall*)(void* query);
        Load g_load = nullptr;
        Recreate g_recreate = nullptr;
        MakeQuery g_makeQuery = nullptr;
        EndQuery g_endQuery = nullptr;
        thread_local bool t_loading = false;

        struct Texture
        {
            void* data;   // NiDX9SourceTextureData, which lives as long as it holds the texture
            IDirect3DTexture9* texture;
            std::string name;
            Prefs prefs;
        };
        class Mark;
        std::mutex g_listLock;   // the two lists; nothing of DirectX's or the game's is called under it
        std::unordered_map<Mark*, Texture> g_textures;
        std::unordered_set<IDirect3DQuery9**> g_queries;   // BSOcclusionQuery: only a pointer to DirectX's
        unsigned g_back = 0, g_notBack = 0;

        constexpr GUID kMark = {0x5b1d6f0e, 0x7a43, 0x4a0c, {0x9d, 0x21, 0x3c, 0x5e, 0x88, 0x0f, 0x61, 0xb7}};

        // DirectX lets go of it when the texture is gone, whoever held it last
        class Mark final : public IUnknown
        {
        public:
            HRESULT __stdcall QueryInterface(REFIID, void** out) override { return *out = nullptr, E_NOINTERFACE; }
            ULONG __stdcall AddRef() override { return InterlockedIncrement(&m_refs); }
            ULONG __stdcall Release() override
            {
                LONG left = InterlockedDecrement(&m_refs);
                if (!left)
                {
                    {
                        std::lock_guard hold(g_listLock);
                        g_textures.erase(this);
                    }
                    delete this;
                }
                return left;
            }

        private:
            LONG m_refs = 1;
        };

        // In a query's place while there is no device: the game never looks for null, but it knows a query can fail
        class NoQuery final : public IDirect3DQuery9
        {
        public:
            HRESULT __stdcall QueryInterface(REFIID, void** out) override { return *out = nullptr, E_NOINTERFACE; }
            ULONG __stdcall AddRef() override { return 2; }
            ULONG __stdcall Release() override { return 1; }
            HRESULT __stdcall GetDevice(IDirect3DDevice9** out) override { return *out = nullptr, D3DERR_INVALIDCALL; }
            D3DQUERYTYPE __stdcall GetType() override { return D3DQUERYTYPE_OCCLUSION; }
            DWORD __stdcall GetDataSize() override { return sizeof(DWORD); }
            HRESULT __stdcall Issue(DWORD) override { return D3DERR_DEVICELOST; }
            HRESULT __stdcall GetData(void* out, DWORD size, DWORD) override
            {
                if (out)
                    std::memset(out, 0, size);
                return D3DERR_DEVICELOST;
            }
        };
        NoQuery g_noQuery;

        IDirect3DDevice9* Device(void* renderer)
        {
            return *reinterpret_cast<IDirect3DDevice9**>(static_cast<uint8_t*>(renderer) + addr::kRendererDevice);
        }

        IDirect3DBaseTexture9*& Held(void* data)
        {
            return *reinterpret_cast<IDirect3DBaseTexture9**>(static_cast<uint8_t*>(data) + addr::kTextureDataTexture);
        }

        void Remember(void* data, IDirect3DTexture9* texture, const std::string& name, const Prefs& prefs)
        {
            auto* mark = new Mark;
            {
                std::lock_guard hold(g_listLock);
                g_textures[mark] = {data, texture, name, prefs};
            }
            texture->SetPrivateData(kMark, mark, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
            mark->Release();
        }

        bool __fastcall LoadTexture(void* data, void*, const char* name, void* renderer, const Prefs& prefs, void* file)
        {
            const bool outer = t_loading;
            t_loading = name && *name;   // without a name it could not be found again
            const bool made = g_load(data, name, renderer, prefs, file);
            t_loading = outer;
            IDirect3DBaseTexture9* t = made ? Held(data) : nullptr;
            D3DSURFACE_DESC d{};
            if (t && name && *name && t->GetType() == D3DRTYPE_TEXTURE &&
                SUCCEEDED(static_cast<IDirect3DTexture9*>(t)->GetLevelDesc(0, &d)) && d.Pool == D3DPOOL_DEFAULT)
                Remember(data, static_cast<IDirect3DTexture9*>(t), name, prefs);
            return made;
        }

        void* __fastcall QueryMade(void* query, void*)
        {
            {
                std::lock_guard hold(g_listLock);
                g_queries.insert(static_cast<IDirect3DQuery9**>(query));
            }
            g_makeQuery(query);
            if (auto*& q = *static_cast<IDirect3DQuery9**>(query); !q)   // no device just now
                q = &g_noQuery;
            return query;
        }

        void __fastcall QueryGone(void* query, void*)
        {
            {
                std::lock_guard hold(g_listLock);
                g_queries.erase(static_cast<IDirect3DQuery9**>(query));
            }
            g_endQuery(query);
        }

        std::vector<Texture> Textures()
        {
            std::lock_guard hold(g_listLock);
            std::vector<Texture> all;
            all.reserve(g_textures.size());
            for (const auto& [mark, t] : g_textures)
                all.push_back(t);
            return all;
        }

        std::vector<IDirect3DQuery9**> Queries()
        {
            std::lock_guard hold(g_listLock);
            return {g_queries.begin(), g_queries.end()};
        }

        // A tiny one DirectX keeps a copy of, so it can stay through any number of refused resets
        IDirect3DTexture9* TinyTexture(IDirect3DDevice9* device)
        {
            IDirect3DTexture9* t = nullptr;
            if (FAILED(device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)))
                return nullptr;
            if (D3DLOCKED_RECT r{}; SUCCEEDED(t->LockRect(0, &r, nullptr, 0)))
            {
                *static_cast<DWORD*>(r.pBits) = 0xFF808080;
                t->UnlockRect(0);
            }
            return t;
        }

        bool InVideoMemory(IDirect3DTexture9* t)
        {
            D3DSURFACE_DESC d{};
            return SUCCEEDED(t->GetLevelDesc(0, &d)) && d.Pool == D3DPOOL_DEFAULT;
        }

        void LetGo(IDirect3DDevice9* device)
        {
            for (DWORD i = 0; i < 16; ++i)
                device->SetTexture(i, nullptr);
            for (DWORD i = D3DVERTEXTEXTURESAMPLER0; i <= D3DVERTEXTEXTURESAMPLER3; ++i)
                device->SetTexture(i, nullptr);
            for (IDirect3DQuery9** q : Queries())
                if (*q && *q != &g_noQuery)
                {
                    (*q)->Release();
                    *q = &g_noQuery;
                }
            for (const Texture& t : Textures())
            {
                if (Held(t.data) != t.texture || !InVideoMemory(t.texture))
                    continue;
                IDirect3DTexture9* tiny = TinyTexture(device);
                Held(t.data) = tiny;
                if (tiny)
                    Remember(t.data, tiny, t.name, t.prefs);
                else
                    ++g_notBack;
                t.texture->Release();
            }
        }

        void MakeAgain(void* renderer, IDirect3DDevice9* device)
        {
            for (IDirect3DQuery9** q : Queries())
                if (*q == &g_noQuery && FAILED(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, q)))
                    *q = &g_noQuery;
            unsigned back = 0, lost = 0;
            const DWORD from = GetTickCount();
            for (const Texture& t : Textures())
            {
                if (Held(t.data) != t.texture || InVideoMemory(t.texture))
                    continue;
                Held(t.data) = nullptr;
                if (LoadTexture(t.data, nullptr, t.name.c_str(), renderer, t.prefs, nullptr) && Held(t.data))
                {
                    t.texture->Release();
                    ++back;
                    continue;
                }
                Held(t.data) = t.texture;
                if (++lost <= 5)
                    LOG_WARN("Graphics device: texture %s could not be made again", t.name.c_str());
            }
            g_back += back;
            g_notBack += lost;
            LOG_INFO("Graphics device: back; %u textures made again in %lu ms, %u not", back, GetTickCount() - from, lost);
        }

        bool __fastcall RecreateDevice(void* renderer, void*)
        {
            IDirect3DDevice9* device = Device(renderer);
            auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<uint8_t*>(renderer) + addr::kRendererLock);
            EnterCriticalSection(lock);
            LetGo(device);
            const bool made = g_recreate(renderer);
            static bool s_told = false;
            if (made)
                MakeAgain(renderer, device);
            else if (!s_told)
                LOG_WARN("Graphics device: DirectX doesn't give it back yet; the game keeps asking");
            s_told = !made;
            LeaveCriticalSection(lock);
            return made;
        }
    }

    void InstallDeviceBack()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        constexpr uint8_t kRecreateStart[] = {0x83, 0xEC, 0x10, 0x53, 0x55, 0x56, 0x8B, 0xD9};
        constexpr uint8_t kMakeStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D, 0xF4};
        constexpr uint8_t kEndStart[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};
        constexpr uint8_t kLoadStart[] = {0x81, 0xEC, 0x50, 0x05, 0x00, 0x00};
        // the end first: a query on the list must never go unseen
        HookStart(addr::kQueryEnd, kEndStart, sizeof(kEndStart),
            reinterpret_cast<const void*>(&QueryGone), g_endQuery);
        if (g_endQuery)
            HookStart(addr::kQueryMake, kMakeStart, sizeof(kMakeStart),
                reinterpret_cast<const void*>(&QueryMade), g_makeQuery);
        if (g_makeQuery)
            HookStart(addr::kRecreateDevice, kRecreateStart, sizeof(kRecreateStart),
                reinterpret_cast<const void*>(&RecreateDevice), g_recreate);
        if (g_recreate)
            HookStart(addr::kLoadTexture, kLoadStart, sizeof(kLoadStart),
                reinterpret_cast<const void*>(&LoadTexture), g_load);
        if (g_load)
            LOG_INFO("Graphics device: the picture comes back when Windows took it away");
        else
            LOG_WARN("Graphics device: the game's code isn't as expected (%s); left as the game does it, so textures stay in "
                "its memory too", !g_endQuery ? "query end" : !g_makeQuery ? "query start" : !g_recreate ? "reset" :
                "texture load");
    }

    bool TextureComesBack() { return t_loading; }

#ifdef NVCOOP_LAB
    std::string LabDeviceBack()
    {
        std::lock_guard hold(g_listLock);
        return "queries=" + std::to_string(g_queries.size()) + " textures=" + std::to_string(g_textures.size()) + " back=" +
            std::to_string(g_back) + " notback=" + std::to_string(g_notBack);
    }
#endif
}
