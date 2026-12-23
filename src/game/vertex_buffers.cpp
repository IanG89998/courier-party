// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/vertex_buffers.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>
#include <d3d9.h>

#include <atomic>
#include <cstdint>

// NiUnsharedGeometryGroup::CreateChip asks DirectX for a vertex buffer and doesn't look whether it got one. When DirectX
// says no, the game keeps whatever was on its stack as the buffer and calls it a moment later (FalloutNV.exe+A76871,
// seen while a far area's land was drawn for the first time).
// Here the game gets no buffer then. The code that fills buffers knows that answer; the code that draws
// (NiD3DShader's stream setup) doesn't, so there an absent buffer becomes an empty stream, which DirectX takes. The model
// isn't drawn, and the game asks again the next time it should be.
namespace game
{
    namespace
    {
        // NiGeometryBufferData
        constexpr uint32_t kFvf = 0x0C, kSoftware = 0x14, kVertices = 0x1C, kStreams = 0x20, kStrides = 0x24;
        constexpr uint32_t kGroupDevice = 0x08;

        // NiVBChip, 0x20 bytes, from the game's own pool: the game frees it
        struct Chip
        {
            uint32_t index;
            void* block;
            IDirect3DVertexBuffer9* buffer;
            uint32_t offset, lockFlags, size;
            Chip *next, *previous;
        };
        static_assert(sizeof(Chip) == 0x20);

        using CreateFn = Chip*(__thiscall*)(void* group, uint8_t* data, uint32_t stream);
        CreateFn g_create = nullptr;   // the game's own
        std::atomic<uint32_t> g_refused{0};

        template <class T>
        T ReadAt(const void* object, uint32_t offset)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(object) + offset);
        }

        void Tell(HRESULT why, uint32_t size)
        {
            uint32_t n = ++g_refused;
            if (n <= 5 || n % 1000 == 0)
                LOG_WARN("Graphics: DirectX refused a vertex buffer (%08lX, %u bytes); that model isn't drawn for now "
                    "(%u so far)", static_cast<unsigned long>(why), size, n);
        }

#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        Chip* __fastcall Create(void* group, void*, uint8_t* data, uint32_t stream)
        {
#ifdef NVCOOP_LAB
            if (g_off)
                return g_create(group, data, stream);
#endif
            uint32_t stride = stream < ReadAt<uint32_t>(data, kStreams) ? ReadAt<const uint32_t*>(data, kStrides)[stream] : 0;
            uint32_t size = stride * ReadAt<uint32_t>(data, kVertices);
            DWORD usage = D3DUSAGE_WRITEONLY | (ReadAt<bool>(data, kSoftware) ? D3DUSAGE_SOFTWAREPROCESSING : 0);
            D3DPOOL pool = *reinterpret_cast<const bool*>(addr::kVideoMemoryPool) ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED;
            auto* device = ReadAt<IDirect3DDevice9*>(group, kGroupDevice);
            IDirect3DVertexBuffer9* buffer = nullptr;
            HRESULT made = device->CreateVertexBuffer(size, usage, ReadAt<DWORD>(data, kFvf), pool, &buffer, nullptr);
            if (FAILED(made) || !buffer)
                return Tell(made, size), nullptr;
            auto* chip = static_cast<Chip*>(reinterpret_cast<void*(__cdecl*)(uint32_t)>(addr::kNiNew)(sizeof(Chip)));
            if (!chip)
                return buffer->Release(), nullptr;
            *chip = {0, nullptr, buffer, 0, 0, size, nullptr, nullptr};
            return chip;
        }

        // mov ecx, [ecx+8] (the buffer of the stream's NiVBChip); mov eax, [ebx+14h]
        constexpr uint8_t kStreamBytes[] = {0x8B, 0x49, 0x08, 0x8B, 0x43, 0x14};
        const uintptr_t g_streamBack = addr::kStreamBuffer + sizeof(kStreamBytes);

        __declspec(naked) void StreamBuffer()
        {
            __asm {
                test ecx, ecx
                je none
                mov ecx, dword ptr [ecx + 8]
            none:
                mov eax, dword ptr [ebx + 0x14]
                jmp dword ptr [g_streamBack]
            }
        }

        bool Put(void** slot, void* with)
        {
            DWORD old;
            if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
                return false;
            *slot = with;
            VirtualProtect(slot, sizeof(*slot), old, &old);
            return true;
        }
    }

    void FixVertexBuffers()
    {
        if (g_create)
            return;
        auto** slot = reinterpret_cast<void**>(addr::kUnsharedCreateChipSlot);
        uint8_t* start = nullptr;   // not needed: ours does the whole of it
        // a jump at its start is another mod's, which then has the say
        if (*slot == reinterpret_cast<void*>(addr::kUnsharedCreateChip) && *static_cast<uint8_t*>(*slot) != 0xE9 &&
            HookStart(addr::kStreamBuffer, kStreamBytes, sizeof(kStreamBytes), reinterpret_cast<const void*>(&StreamBuffer),
                start))
        {
            g_create = reinterpret_cast<CreateFn>(*slot);
            if (Put(slot, reinterpret_cast<void*>(&Create)))
                return LOG_INFO("Graphics: a vertex buffer DirectX refuses is no longer used (%08X)",
                    static_cast<uint32_t>(addr::kUnsharedCreateChip));
            g_create = nullptr;
        }
        LOG_WARN("Graphics: the game's code isn't as expected at %08X; left alone, so a vertex buffer DirectX refuses can "
            "still crash the game", static_cast<uint32_t>(addr::kUnsharedCreateChipSlot));
    }

#ifdef NVCOOP_LAB
    namespace
    {
        using MakeFn = HRESULT(__stdcall*)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
        MakeFn g_make = nullptr;
        std::atomic<bool> g_fail{false};
        std::atomic<uint32_t> g_labRefused{0};

        // like DirectX here, it leaves the caller's pointer as it was
        HRESULT __stdcall Make(IDirect3DDevice9* d, UINT size, DWORD usage, DWORD fvf, D3DPOOL pool,
            IDirect3DVertexBuffer9** out, HANDLE* shared)
        {
            if (g_fail)
                return ++g_labRefused, D3DERR_OUTOFVIDEOMEMORY;
            return g_make(d, size, usage, fvf, pool, out, shared);
        }
    }

    void LabBufferFix(bool fixed) { g_off = !fixed; }

    std::string LabBufferFail(bool fail)
    {
        uint8_t* renderer = *reinterpret_cast<uint8_t**>(0x011C73B4);   // NiDX9Renderer
        auto* device = renderer ? ReadAt<IDirect3DDevice9*>(renderer, 0x288) : nullptr;
        if (!device)
            return "no device";
        if (!g_make)
        {
            void** slot = *reinterpret_cast<void***>(device) + 26;
            g_make = reinterpret_cast<MakeFn>(*slot);
            Put(slot, reinterpret_cast<void*>(&Make));
        }
        g_fail = fail;
        return LabBuffers();
    }

    std::string LabBuffers()
    {
        return "bufferfix=" + std::to_string(g_off ? 0 : 1) + " fail=" + std::to_string(g_fail ? 1 : 0) + " refused=" +
            std::to_string(g_labRefused) + " caught=" + std::to_string(g_refused) +
            " videopool=" + std::to_string(*reinterpret_cast<const bool*>(addr::kVideoMemoryPool));
    }
#endif
}
