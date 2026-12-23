// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "dev/video_watch.h"

#include "display.h"
#include "log.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace dev
{
    namespace
    {
        // {8B0C1D53-5C0E-4B0B-9A47-6B1E0C7D2F11}
        constexpr GUID kMark = {0x8b0c1d53, 0x5c0e, 0x4b0b, {0x9a, 0x47, 0x6b, 0x1e, 0x0c, 0x7d, 0x2f, 0x11}};
        using Stack = std::array<void*, 10>;

        struct Held
        {
            std::string what;
            Stack stack{};
        };

        std::mutex g_lock;
        std::map<void*, Held> g_held;
        unsigned g_stateBlocks = 0, g_queries = 0;

        // DirectX lets go of it when the thing it marks is gone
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
                        std::lock_guard hold(g_lock);
                        g_held.erase(this);
                    }
                    delete this;
                }
                return left;
            }

        private:
            LONG m_refs = 1;
        };

        void Note(IDirect3DResource9* made, const char* kind, UINT w, UINT h, DWORD usage, DWORD format)
        {
            char what[96];
            std::snprintf(what, sizeof(what), "%s %ux%u usage=%lX format=%lX", kind, w, h, usage, format);
            Held held{what};
            RtlCaptureStackBackTrace(2, static_cast<ULONG>(held.stack.size()), held.stack.data(), nullptr);
            auto* mark = new Mark;
            {
                std::lock_guard hold(g_lock);
                g_held[mark] = std::move(held);
            }
            made->SetPrivateData(kMark, mark, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
            mark->Release();
        }

        // One game function each: DirectX's own, then a note of what it made
        using Dev = IDirect3DDevice9*;
        HRESULT(__stdcall* g_texture)(Dev, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**, HANDLE*);
        HRESULT(__stdcall* g_volume)(Dev, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*);
        HRESULT(__stdcall* g_cube)(Dev, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9**, HANDLE*);
        HRESULT(__stdcall* g_vertices)(Dev, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
        HRESULT(__stdcall* g_indices)(Dev, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*);
        HRESULT(__stdcall* g_target)(Dev, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
        HRESULT(__stdcall* g_depth)(Dev, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
        HRESULT(__stdcall* g_plain)(Dev, UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9**, HANDLE*);
        HRESULT(__stdcall* g_block)(Dev, D3DSTATEBLOCKTYPE, IDirect3DStateBlock9**);
        HRESULT(__stdcall* g_query)(Dev, D3DQUERYTYPE, IDirect3DQuery9**);
        HRESULT(__stdcall* g_chain)(Dev, D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**);
        HRESULT(__stdcall* g_createDevice)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, Dev*);

        HRESULT __stdcall Texture(Dev d, UINT w, UINT h, UINT n, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DTexture9** out, HANDLE* s)
        {
            HRESULT r = g_texture(d, w, h, n, u, f, p, out, s);
            if (SUCCEEDED(r) && p == D3DPOOL_DEFAULT)
                Note(*out, "texture", w, h, u, f);
            return r;
        }

        HRESULT __stdcall Volume(Dev d, UINT w, UINT h, UINT z, UINT n, DWORD u, D3DFORMAT f, D3DPOOL p,
            IDirect3DVolumeTexture9** out, HANDLE* s)
        {
            HRESULT r = g_volume(d, w, h, z, n, u, f, p, out, s);
            if (SUCCEEDED(r) && p == D3DPOOL_DEFAULT)
                Note(*out, "volume", w, h, u, f);
            return r;
        }

        HRESULT __stdcall Cube(Dev d, UINT w, UINT n, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DCubeTexture9** out, HANDLE* s)
        {
            HRESULT r = g_cube(d, w, n, u, f, p, out, s);
            if (SUCCEEDED(r) && p == D3DPOOL_DEFAULT)
                Note(*out, "cube", w, w, u, f);
            return r;
        }

        HRESULT __stdcall Vertices(Dev d, UINT size, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer9** out, HANDLE* s)
        {
            HRESULT r = g_vertices(d, size, u, fvf, p, out, s);
            if (SUCCEEDED(r) && p == D3DPOOL_DEFAULT)
                Note(*out, "vertices", 0, 0, u, fvf);
            return r;
        }

        HRESULT __stdcall Indices(Dev d, UINT size, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DIndexBuffer9** out, HANDLE* s)
        {
            HRESULT r = g_indices(d, size, u, f, p, out, s);
            if (SUCCEEDED(r) && p == D3DPOOL_DEFAULT)
                Note(*out, "indices", 0, 0, u, f);
            return r;
        }

        HRESULT __stdcall Target(Dev d, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE m, DWORD q, BOOL l,
            IDirect3DSurface9** out, HANDLE* s)
        {
            HRESULT r = g_target(d, w, h, f, m, q, l, out, s);
            if (SUCCEEDED(r))
                Note(*out, "target", w, h, 0, f);
            return r;
        }

        HRESULT __stdcall Depth(Dev d, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE m, DWORD q, BOOL l,
            IDirect3DSurface9** out, HANDLE* s)
        {
            HRESULT r = g_depth(d, w, h, f, m, q, l, out, s);
            if (SUCCEEDED(r))
                Note(*out, "depth", w, h, 0, f);
            return r;
        }

        HRESULT __stdcall Plain(Dev d, UINT w, UINT h, D3DFORMAT f, D3DPOOL p, IDirect3DSurface9** out, HANDLE* s)
        {
            HRESULT r = g_plain(d, w, h, f, p, out, s);
            if (SUCCEEDED(r) && p == D3DPOOL_DEFAULT)
                Note(*out, "plain", w, h, 0, f);
            return r;
        }

        HRESULT __stdcall Block(Dev d, D3DSTATEBLOCKTYPE t, IDirect3DStateBlock9** out)
        {
            ++g_stateBlocks;
            return g_block(d, t, out);
        }

        HRESULT __stdcall Query(Dev d, D3DQUERYTYPE t, IDirect3DQuery9** out)
        {
            if (out && ++g_queries <= 8)
            {
                Stack at{};
                RtlCaptureStackBackTrace(1, 6, at.data(), nullptr);
                LOG_INFO("Video watch: a query of type %d by %p %p %p", t, at[0], at[1], at[2]);
            }
            HRESULT r = g_query(d, t, out);
            return r;
        }

        HRESULT __stdcall Chain(Dev d, D3DPRESENT_PARAMETERS* p, IDirect3DSwapChain9** out)
        {
            LOG_INFO("Video watch: another swap chain made");
            return g_chain(d, p, out);
        }

        template <class Fn>
        void Take(void** table, int slot, Fn ours, Fn& before)
        {
            if (table[slot] == reinterpret_cast<void*>(ours))
                return;
            DWORD old;
            if (!VirtualProtect(table + slot, sizeof(void*), PAGE_READWRITE, &old))
                return;
            before = reinterpret_cast<Fn>(table[slot]);
            table[slot] = reinterpret_cast<void*>(ours);
            VirtualProtect(table + slot, sizeof(void*), old, &old);
        }

        HRESULT __stdcall CreateDevice(IDirect3D9* d3d, UINT card, D3DDEVTYPE type, HWND window, DWORD how,
            D3DPRESENT_PARAMETERS* p, Dev* out)
        {
            HRESULT r = g_createDevice(d3d, card, type, window, how, p, out);
            if (FAILED(r) || !out || !*out)
                return r;
            void** table = *reinterpret_cast<void***>(*out);
            Take(table, 13, &Chain, g_chain);
            Take(table, 23, &Texture, g_texture);
            Take(table, 24, &Volume, g_volume);
            Take(table, 25, &Cube, g_cube);
            Take(table, 26, &Vertices, g_vertices);
            Take(table, 27, &Indices, g_indices);
            Take(table, 28, &Target, g_target);
            Take(table, 29, &Depth, g_depth);
            Take(table, 36, &Plain, g_plain);
            Take(table, 59, &Block, g_block);
            Take(table, 118, &Query, g_query);
            LOG_INFO("Video watch: on");
            return r;
        }

        std::string Where(void* at)
        {
            HMODULE m = nullptr;
            char name[MAX_PATH] = "?";
            if (at && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    static_cast<char*>(at), &m))
                GetModuleFileNameA(m, name, sizeof(name));
            const char* file = std::strrchr(name, '\\');
            char out[80];
            std::snprintf(out, sizeof(out), "%.40s+%X", file ? file + 1 : name,
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(at) - reinterpret_cast<uintptr_t>(m)));
            return out;
        }
    }

    void WatchVideoMemory()
    {
        // the game looks DirectX up by name, so there is no import to change; every IDirect3D9 has the same table
        using CreateFn = IDirect3D9*(WINAPI*)(UINT);
        HMODULE dx = LoadLibraryW(L"d3d9.dll");
        auto create = dx ? reinterpret_cast<CreateFn>(GetProcAddress(dx, "Direct3DCreate9")) : nullptr;
        IDirect3D9* d3d = create ? create(D3D_SDK_VERSION) : nullptr;
        if (!d3d)
            return LOG_WARN("Video watch: no DirectX 9");
        Take(*reinterpret_cast<void***>(d3d), 16, &CreateDevice, g_createDevice);
        d3d->Release();
    }

    void LogVideoMemoryLeft()
    {
        std::map<std::string, unsigned> groups;
        size_t all = 0;
        {
            std::lock_guard hold(g_lock);
            all = g_held.size();
            for (const auto& [mark, h] : g_held)
            {
                std::string line = h.what + " by";
                for (void* at : h.stack)
                    if (at)
                        line += " " + Where(at);
                ++groups[line];
            }
        }
        std::vector<std::pair<unsigned, std::string>> most;
        for (auto& [line, n] : groups)
            most.push_back({n, line});
        std::sort(most.rbegin(), most.rend());
        LOG_INFO("Video watch: %u left in video memory only, %u kinds; %u state blocks and %u queries made so far", static_cast<unsigned>(all),
            static_cast<unsigned>(most.size()), g_stateBlocks, g_queries);
        for (size_t i = 0; i < most.size() && i < 60; ++i)
            LOG_INFO("Video watch: %u x %s", most[i].first, most[i].second.c_str());
    }
}
