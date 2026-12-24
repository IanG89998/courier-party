// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "crash.h"
#include "game/cell_lock.h"

#include "coop/recorder.h"
#include "game/child_finished.h"
#include "game/heap_guard.h"
#include "game/physics_guard.h"
#include "game/game.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "log.h"
#include "video.h"

#include <atomic>
#include <crtdbg.h>
#include <cstdint>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <exception>
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <vector>

namespace
{
    LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
    LPTOP_LEVEL_EXCEPTION_FILTER g_first = nullptr;
    LONG g_dumped = 0;

    void* g_spare = nullptr;
    HANDLE g_dumpWanted = nullptr, g_dumpDone = nullptr;
    HANDLE g_dumpWriter = nullptr;
    EXCEPTION_POINTERS* g_dumpInfo = nullptr;
    DWORD g_dumpThread = 0;
    char g_dumpPath[MAX_PATH];

    bool CopyLog(const char* from, const char* to)
    {
        HANDLE in = CreateFileA(from, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, 0, nullptr);
        if (in == INVALID_HANDLE_VALUE)
            return false;
        HANDLE out = CreateFileA(to, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (out == INVALID_HANDLE_VALUE)
        {
            CloseHandle(in);
            return false;
        }
        static char buffer[64 * 1024];
        DWORD got = 0, wrote = 0;
        bool ok = true;
        while (ok && ReadFile(in, buffer, sizeof(buffer), &got, nullptr) && got)
            ok = WriteFile(out, buffer, got, &wrote, nullptr) && wrote == got;
        CloseHandle(out);
        CloseHandle(in);
        return ok;
    }

    void Dump(EXCEPTION_POINTERS* info, DWORD thread)
    {
        HANDLE file = CreateFileA(g_dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return LOG_ERROR("Couldn't make the crash dump file %s (error %lu)", g_dumpPath, GetLastError());
        MINIDUMP_EXCEPTION_INFORMATION mei{thread, info, FALSE};
        BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
            static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo),
            info ? &mei : nullptr, nullptr, nullptr);
        DWORD error = ok ? 0 : GetLastError();
        CloseHandle(file);
        if (ok)
            LOG_ERROR("Crash dump written: %s (send it with this log)", g_dumpPath);
        else
            LOG_ERROR("Couldn't write the crash dump %s (error %08lX); the stack above is in the log", g_dumpPath,
                error);
        char logCopy[MAX_PATH];
        std::snprintf(logCopy, sizeof(logCopy), "%s", g_dumpPath);
        if (char* dot = std::strrchr(logCopy, '.'))
            std::snprintf(dot, sizeof(logCopy) - (dot - logCopy), ".log");
        Log::Flush();
        if (Log::FilePath()[0] && !CopyLog(Log::FilePath(), logCopy))
            LOG_ERROR("Couldn't copy the log to %s (error %lu)", logCopy, GetLastError());
    }

    DWORD WINAPI DumpThread(void*)
    {
        WaitForSingleObject(g_dumpWanted, INFINITE);
        Dump(g_dumpInfo, g_dumpThread);
        SetEvent(g_dumpDone);
        return 0;
    }

    void WriteDump(EXCEPTION_POINTERS* info, bool fatal = true)
    {
        static LONG s_errorDumped = 0;
        if (InterlockedExchange(fatal ? &g_dumped : &s_errorDumped, 1) != 0)
            return;
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::snprintf(g_dumpPath, sizeof(g_dumpPath), "NVCoop-crash-%04d%02d%02d-%02d%02d%02d.dmp",
            t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        if (!fatal)
            return Dump(info, GetCurrentThreadId());
        if (g_spare)
        {
            VirtualFree(g_spare, 0, MEM_RELEASE);
            g_spare = nullptr;
        }
        if (g_dumpWanted && g_dumpDone)
        {
            if (WaitForSingleObject(g_dumpWriter, 0) == WAIT_OBJECT_0)
                return LOG_ERROR("No crash dump: the game was closing (the stack above says where)");
            g_dumpInfo = info;
            g_dumpThread = GetCurrentThreadId();
            SetEvent(g_dumpWanted);
            if (WaitForSingleObject(g_dumpDone, 60000) == WAIT_OBJECT_0)
                return;
            LOG_ERROR("The crash dump took over a minute; going on without it");
            return;
        }
        Dump(info, GetCurrentThreadId());
    }

    void DumpHere(bool fatal)
    {
        __try
        {
            RaiseException(0xE0C00000, 0, 0, nullptr);
        }
        __except (WriteDump(GetExceptionInformation(), fatal), EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    bool IsCode(uintptr_t v)
    {
        MEMORY_BASIC_INFORMATION m;
        return v > 0x10000 && VirtualQuery(reinterpret_cast<void*>(v), &m, sizeof(m)) && m.State == MEM_COMMIT &&
            (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
    }

    // How many bytes from v on can be read without faulting, up to the end of its memory region (0 if none). The
    // reporter checks before it reads, so it never trips a fault itself (a guard page touched under __try would also
    // lose its guard and break that thread's stack later); its __try blocks are only a backstop.
    uintptr_t ReadableFrom(uintptr_t v)
    {
        MEMORY_BASIC_INFORMATION m;
        constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (v < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(v), &m, sizeof(m)) || m.State != MEM_COMMIT ||
            (m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(m.Protect & kReadable))
            return 0;
        return reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize - v;
    }

    bool Readable(uintptr_t v, size_t size)
    {
        return ReadableFrom(v) >= size;
    }

    // The end of a stack scan from esp: at most `bytes` on, and never past the committed stack.
    uintptr_t StackEnd(uintptr_t esp, uintptr_t bytes)
    {
        uintptr_t readable = ReadableFrom(esp);
        return esp + (readable < bytes ? readable : bytes);
    }

    int ScanStack(uintptr_t esp, uintptr_t* out, int max)
    {
        int n = 0;
        uintptr_t end = StackEnd(esp, 0x4000);
        __try
        {
            for (uintptr_t p = esp; p + 4 <= end && n < max; p += 4)
            {
                uintptr_t v = *reinterpret_cast<const uintptr_t*>(p);
                if (IsCode(v))
                    out[n++] = v;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
        return n;
    }

    void Describe(uintptr_t address, char* out, size_t size)
    {
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(address), &module))
            GetModuleFileNameA(module, path, MAX_PATH);
        const char* name = std::strrchr(path, '\\');
        std::snprintf(out, size, "%s+%lX", name ? name + 1 : path,
            static_cast<unsigned long>(address - reinterpret_cast<uintptr_t>(module)));
    }

    // A game reference (placed object, NPC or creature) whose pointer is in a register or on the stack: likely the one
    // the crashing code was working on. Named in the log so a rare crash says which object it was.
    struct StackRef
    {
        uint32_t id, type, flags, base, cell;
    };

    bool ReadRef(uintptr_t p, uintptr_t imageStart, uintptr_t imageEnd, StackRef& out)
    {
        constexpr uint8_t kFormTypeRef = 0x3A, kFormTypeNpcRef = 0x3B, kFormTypeCreatureRef = 0x3C;
        if (p < 0x10000 || (p & 3) || !Readable(p, 17 * 4))
            return false;
        __try
        {
            const auto* f = reinterpret_cast<const uint32_t*>(p);
            uint8_t type = static_cast<uint8_t>(f[1]);
            if (f[0] < imageStart || f[0] >= imageEnd || IsCode(f[0]) || !f[3] ||
                (type != kFormTypeRef && type != kFormTypeNpcRef && type != kFormTypeCreatureRef))
                return false;
            auto idOf = [](uint32_t form) {
                return form && Readable(form, 4 * 4) ? reinterpret_cast<const uint32_t*>(form)[3] : 0u;
            };
            out = {f[3], type, f[2], idOf(f[8]), idOf(f[16])};
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

#ifdef NVCOOP_LAB
    void LogFreed(const CONTEXT* c)
    {
        uint32_t values[6 + 256] = {c->Ecx, c->Esi, c->Edi, c->Ebx, c->Eax, c->Edx};
        int n = 6;
        uintptr_t end = StackEnd(c->Esp, 0x400);
        __try
        {
            for (uintptr_t p = c->Esp; p + 4 <= end && n < 6 + 256; p += 4)
                values[n++] = *reinterpret_cast<const uint32_t*>(p);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
        game::LogFreedPhysics(values, n);
        game::LogFreedHeap(values, n);
    }
#endif

    void LogStackRefs(const CONTEXT* c)
    {
        auto image = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
        uintptr_t imageEnd = image + nt->OptionalHeader.SizeOfImage;
        constexpr int kMax = 6;
        StackRef found[kMax];
        int n = 0;
        auto consider = [&](uintptr_t p) {
            StackRef r;
            if (n >= kMax || !ReadRef(p, image, imageEnd, r))
                return;
            for (int i = 0; i < n; ++i)
                if (found[i].id == r.id)
                    return;
            found[n++] = r;
        };
        for (uintptr_t v : {c->Ecx, c->Esi, c->Edi, c->Ebx, c->Eax, c->Edx})
            consider(v);
        uintptr_t end = StackEnd(c->Esp, 0x1000);
        __try
        {
            for (uintptr_t p = c->Esp; p + 4 <= end && n < kMax; p += 4)
                consider(*reinterpret_cast<const uintptr_t*>(p));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
        for (int i = 0; i < n; ++i)
            LOG_ERROR("Object near the crash: %08X (%s; base %08X, cell %08X, flags %08X%s%s)", found[i].id,
                found[i].type == 0x3B ? "NPC" : found[i].type == 0x3C ? "creature" : "object", found[i].base,
                found[i].cell, found[i].flags, found[i].flags & 0x800 ? ", disabled" : "",
                found[i].flags & 0x20 ? ", deleted" : "");
    }

    // Johnny Guitar keeps 8 references of its own for its camera overlay, made after each load. The game crashed twice on
    // one of them a few seconds after a load (+30D0D, +21896), and no dump holds their table. Only for the version of the
    // plugin whose table is known, and every address is looked at before it is read: the table may be what is broken.
    constexpr DWORD kOverlayPluginStamp = 0x6A1A9B80;
    constexpr uintptr_t kOverlayTable = 0x46724, kOverlayRefs = 8;

    void LogOverlayRefs(HMODULE plugin)
    {
        auto base = reinterpret_cast<uintptr_t>(plugin);
        auto word = [](uintptr_t at, uint32_t& out) {
            if ((at & 3) || !Readable(at, 4))
                return false;
            __try
            {
                out = *reinterpret_cast<const volatile uint32_t*>(at);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        };
        uint32_t header = 0, stamp = 0;
        if (!word(base + 0x3C, header) || !word(base + header + 8, stamp) || stamp != kOverlayPluginStamp)
            return LOG_ERROR("Overlay: another version of the plugin (%08X), its table isn't known", stamp);
        constexpr uint32_t kRefTable = 0x0102F55C;   // the function table of a plain TESObjectREFR
        for (uintptr_t i = 0; i < kOverlayRefs; ++i)
        {
            uintptr_t slot = base + kOverlayTable + 4 * i;
            uint32_t ref = 0;
            if (!word(slot, ref))
            {
                LOG_ERROR("Overlay %u: the table can't be read here", static_cast<unsigned>(i));
                continue;
            }
            if (!ref)
            {
                LOG_ERROR("Overlay %u: none", static_cast<unsigned>(i));
                continue;
            }
            MEMORY_BASIC_INFORMATION m{};
            VirtualQuery(reinterpret_cast<void*>(static_cast<uintptr_t>(ref)), &m, sizeof(m));
            if (!Readable(ref, 0x68))
            {
                LOG_ERROR("Overlay %u: %08X can't be read (%s)", static_cast<unsigned>(i), ref,
                    m.State == MEM_COMMIT ? "protected, or it ends too soon" :
                    m.State == MEM_RESERVE ? "given back, its block still set aside" : "no memory there");
                continue;
            }
            uint32_t w[4] = {}, drawn = 0, model = 0, modelTable = 0;
            for (int k = 0; k < 4; ++k)
                word(ref + 4 * k, w[k]);
            word(ref + 0x64, drawn);
            bool hasModel = drawn && word(drawn + 0x14, model) && model;
            bool modelRead = hasModel && word(model, modelTable);
            LOG_ERROR("Overlay %u: %08X %s (%08X %08X %08X %08X), drawn by %08X, model %08X%s, its table %08X",
                static_cast<unsigned>(i), ref,
                w[0] == kRefTable ? "is a reference" : "is NOT a reference", w[0], w[1], w[2], w[3], drawn, model,
                hasModel && !modelRead ? " (can't be read)" : "", modelTable);
        }
        uint32_t before = 0, after = 0;   // values known from the plugin's code: another writer may have gone over them too
        word(base + kOverlayTable - 4, before);
        word(base + kOverlayTable + 4 * kOverlayRefs, after);
        LOG_ERROR("Overlay: beside the table %08X (8 is right) and %08X", before, after);
    }

    void LogStack(const CONTEXT* c)
    {
        LOG_ERROR("Registers: eax=%08lX ebx=%08lX ecx=%08lX edx=%08lX esi=%08lX edi=%08lX ebp=%08lX esp=%08lX", c->Eax,
            c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
        uintptr_t found[32];
        int n = ScanStack(c->Esp, found, 32);
        std::string line;
        char one[96];
        for (int i = 0; i < n; ++i)
        {
            Describe(found[i], one, sizeof(one));
            line += (line.empty() ? "" : ", ") + std::string(one);
            if ((i + 1) % 8 == 0 || i + 1 == n)
            {
                LOG_ERROR("Stack: %s", line.c_str());
                line.clear();
            }
        }
    }

    LONG WINAPI OnCrash(EXCEPTION_POINTERS* info)
    {
        static LONG depth = 0;
        struct Leave { ~Leave() { InterlockedDecrement(&depth); } } leave;
        LONG in = InterlockedIncrement(&depth);
        if (in == 2)
        {
            LOG_ERROR("Crash: the crash reporter after ours passed it back to ours; it goes to the one before ours");
            return g_first && g_first != g_previous ? g_first(info) : EXCEPTION_CONTINUE_SEARCH;
        }
        if (in > 2)
            return EXCEPTION_CONTINUE_SEARCH;
        static LONG once = 0;
        if (InterlockedExchange(&once, 1) == 0)
        {
            void* address = info->ExceptionRecord->ExceptionAddress;
            HMODULE module = nullptr;
            char moduleName[MAX_PATH] = "unknown";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    static_cast<LPCSTR>(address), &module))
                GetModuleFileNameA(module, moduleName, MAX_PATH);
            auto offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
            VideoGameCrashed();
            LOG_ERROR("CRASH: code %08lX at %p (%s + %lX)", info->ExceptionRecord->ExceptionCode, address,
                moduleName, static_cast<unsigned long>(offset));
            const EXCEPTION_RECORD* e = info->ExceptionRecord;
            if (e->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && e->NumberParameters >= 2)
                LOG_ERROR("It %s memory at %08lX", e->ExceptionInformation[0] == 0 ? "read" :
                    e->ExceptionInformation[0] == 1 ? "wrote" : "ran", static_cast<unsigned long>(e->ExceptionInformation[1]));
            LogStack(info->ContextRecord);
            LogStackRefs(info->ContextRecord);
            AddressSpace a = GetAddressSpace();
            LOG_ERROR("Address space: %u MB free of %u (4 GB patch: %s)", a.freeMb, a.totalMb, a.large ? "yes" : "NO");
            char menus[96];
            game::OpenMenus(menus, sizeof(menus));
            LOG_ERROR("Menus open: %s", menus[0] ? menus : "none");
            const char* moduleFile = std::strrchr(moduleName, '\\');
            if (_stricmp(moduleFile ? moduleFile + 1 : moduleName, "johnnyguitar.dll") == 0)
                LogOverlayRefs(module);
#ifdef NVCOOP_LAB
            LOG_ERROR("Lab: %s", game::LabChildren().c_str());   // how often loading threads had met by now
            LogFreed(info->ContextRecord);
#endif
            rec::Row("crash", rec::Fields().Num("code", info->ExceptionRecord->ExceptionCode));
            rec::Flush();
            WriteDump(info);
        }
        return g_previous ? g_previous(info) : EXCEPTION_CONTINUE_SEARCH;
    }

#ifdef _DEBUG
    int __cdecl OnRuntimeReport(int type, char* message, int* returnValue)
    {
        if (type == _CRT_WARN)
            return FALSE;
        LOG_ERROR("C++ runtime %s: %s", type == _CRT_ASSERT ? "check failed" : "error", message ? message : "");
        static int dumps = 0;
        if (dumps++ < 3)
            DumpHere(false);
        if (returnValue)
            *returnValue = 0;
        return TRUE;
    }
#endif

    void __cdecl OnAbort(int)
    {
        LOG_ERROR("C++ runtime: abort() called");
        DumpHere(true);
    }

    void OnTerminate()
    {
        LOG_ERROR("C++ runtime: an error was never caught (std::terminate)");
        DumpHere(true);
        std::abort();
    }

    void __cdecl OnInvalidParameter(const wchar_t* expression, const wchar_t* function, const wchar_t* file,
        unsigned int line, uintptr_t)
    {
        LOG_ERROR("C++ runtime: invalid parameter (%ls in %ls, %ls:%u)", expression ? expression : L"?",
            function ? function : L"?", file ? file : L"?", line);
        DumpHere(false);
    }
}

AddressSpace GetAddressSpace()
{
    AddressSpace a;
    auto* image = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos->e_lfanew);
    a.large = (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    MEMORYSTATUSEX m{sizeof(m)};
    if (GlobalMemoryStatusEx(&m))
    {
        a.freeMb = static_cast<unsigned>(m.ullAvailVirtual >> 20);
        a.totalMb = static_cast<unsigned>(m.ullTotalVirtual >> 20);
    }
    return a;
}

namespace
{
    std::atomic<DWORD> g_lastBeat{0};
    std::atomic<bool> g_watchFrames{false};
    std::atomic<unsigned> g_largestFreeMb{0};
    HANDLE g_gameThread = nullptr;

    // A load of a save. The game's loop doesn't run then, so the watch for a freeze doesn't either; and two threads that
    // wait for each other leave nothing in the log (both starts of the host's game on 2026-12-23).
    std::atomic<bool> g_loading{false};
    std::atomic<int> g_loadReported{0};   // of this load: 1 the threads are in the log, 2 the dump is written too
    std::atomic<DWORD> g_loadBegan{0};
    constexpr DWORD kLoadLongMs = 12000, kLoadStuckMs = 30000;   // most loads take 1 to 5 s
    constexpr int kLoadReports = 2;

    // Where every thread of the game stands. One is held at a time, only to copy its stack; names are looked up after.
    void LogThreads(const char* about)
    {
        struct Place { DWORD id; uintptr_t at; uintptr_t found[24]; int n; };
        std::vector<DWORD> ids;
        HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (all == INVALID_HANDLE_VALUE)
            return;
        THREADENTRY32 t{};
        t.dwSize = sizeof(t);
        for (BOOL more = Thread32First(all, &t); more; more = Thread32Next(all, &t))
            if (t.th32OwnerProcessID == GetCurrentProcessId() && t.th32ThreadID != GetCurrentThreadId())
                ids.push_back(t.th32ThreadID);
        CloseHandle(all);
        std::vector<Place> places;
        places.reserve(ids.size());
        {
            std::unique_lock<std::mutex> holding(game::HoldingThreads(), std::try_to_lock);
            if (!holding)
                return;
            for (DWORD id : ids)
            {
                HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, id);
                if (!thread)
                    continue;
                Place p{id, 0, {}, 0};
                if (SuspendThread(thread) != static_cast<DWORD>(-1))
                {
                    CONTEXT c = {};
                    c.ContextFlags = CONTEXT_FULL;
                    if (GetThreadContext(thread, &c))
                    {
                        p.at = c.Eip;
                        p.n = ScanStack(c.Esp, p.found, 24);
                    }
                    ResumeThread(thread);
                }
                CloseHandle(thread);
                if (p.at)
                    places.push_back(p);
            }
        }
        const DWORD main = g_gameThread ? GetThreadId(g_gameThread) : 0;
        for (const Place& p : places)
        {
            char one[96];
            Describe(p.at, one, sizeof(one));
            std::string line = one;
            for (int i = 0; i < p.n; ++i)
            {
                Describe(p.found[i], one, sizeof(one));
                line += (i ? ", " : " | ") + std::string(one);
            }
            LOG_WARN("%s: thread %lu%s at %s", about, p.id, p.id == main ? " (the game's main one)" : "", line.c_str());
        }
    }
}

#ifdef NVCOOP_LAB
void LogAllThreads(const char* about) { LogThreads(about); }
#endif

namespace
{
    void LookAtLoad()
    {
        static int s_reports = 0, s_dumps = 0;
        const DWORD took = GetTickCount() - g_loadBegan.load();
        if (!g_loading)
            return;
        if (g_loadReported == 0 && took >= kLoadLongMs && s_reports < kLoadReports)
        {
            g_loadReported = 1;
            ++s_reports;
            LOG_WARN("Load: this save has been loading for %lu s; stuck, or very slow. Where each thread is:", took / 1000);
            Log::Flush();
            LogThreads("Load");
            Log::Flush();
        }
        // The dump holds every thread while it is written and could get stuck itself: later, and after the lines above.
        else if (g_loadReported == 1 && took >= kLoadStuckMs && s_dumps < 1 && !g_dumped)
        {
            g_loadReported = 2;
            ++s_dumps;
            SYSTEMTIME t;
            GetLocalTime(&t);
            std::snprintf(g_dumpPath, sizeof(g_dumpPath), "NVCoop-crash-hang-%04d%02d%02d-%02d%02d%02d.dmp",
                t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            Dump(nullptr, 0);
        }
    }

    DWORD WINAPI FreezeWatch(void*)
    {
        int reports = 0;
        bool reported = false;
        for (;;)
        {
            Sleep(1000);
            CheckCrashReporter();   // Steam puts its own in front some time after the start, and a load can crash
            LookAtLoad();
            DWORD since = GetTickCount() - g_lastBeat.load();
            if (since < 8000 || !g_watchFrames.load())
            {
                reported = false;
                continue;
            }
            if (reported || reports >= 5)
                continue;
            std::unique_lock<std::mutex> holding(game::HoldingThreads(), std::try_to_lock);
            if (!holding)
                continue;
            reported = true;
            ++reports;
            CONTEXT c = {};
            c.ContextFlags = CONTEXT_FULL;
            uintptr_t found[32];
            int n = 0;
            if (SuspendThread(g_gameThread) == static_cast<DWORD>(-1))
                continue;
            bool got = GetThreadContext(g_gameThread, &c) != 0;
            if (got)
                n = ScanStack(c.Esp, found, 32);
            ResumeThread(g_gameThread);
            holding.unlock();
            if (!got)
                continue;
            char at[96];
            Describe(c.Eip, at, sizeof(at));
            LOG_WARN("Freeze: the game has stopped for %lu s (a loading screen, or stuck); it's at %s",
                static_cast<unsigned long>(since / 1000), at);
            std::string line;
            char one[96];
            for (int i = 0; i < n; ++i)
            {
                Describe(found[i], one, sizeof(one));
                line += (line.empty() ? "" : ", ") + std::string(one);
                if ((i + 1) % 8 == 0 || i + 1 == n)
                {
                    LOG_WARN("Freeze stack: %s", line.c_str());
                    line.clear();
                }
            }
#ifdef NVCOOP_LAB
            game::LabCellLocksFrozen();
#endif
        }
    }
}

void WatchLoad(bool loading)
{
    if (loading)
    {
        g_loadBegan = GetTickCount();
        g_loadReported = 0;
    }
    else if (g_loading && g_loadReported != 0)
        LOG_WARN("Load: it went on after all, after %lu s", (GetTickCount() - g_loadBegan.load()) / 1000);
    g_loading = loading;
}

uint32_t FrozenMs()
{
    return g_watchFrames.load() ? GetTickCount() - g_lastBeat.load() : 0;
}

unsigned LargestFreeMb()
{
    SIZE_T largest = 0;
    MEMORY_BASIC_INFORMATION m;
    for (uintptr_t at = 0x10000; VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof(m));)
    {
        if (m.State == MEM_FREE && m.RegionSize > largest)
            largest = m.RegionSize;
        uintptr_t next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
        if (next <= at)
            break;
        at = next;
    }
    g_largestFreeMb.store(static_cast<unsigned>(largest >> 20));
    return static_cast<unsigned>(largest >> 20);
}

unsigned LastLargestFreeMb()
{
    return g_largestFreeMb.load();
}

void StopFreezeWatch()
{
    g_watchFrames.store(false);
}

void FreezeBeat(bool watch)
{
    if (!g_gameThread)
    {
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_gameThread,
            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
        if (g_gameThread)
            if (HANDLE t = CreateThread(nullptr, 64 * 1024, FreezeWatch, nullptr, 0, nullptr))
                CloseHandle(t);
    }
    g_lastBeat.store(GetTickCount());
    g_watchFrames.store(watch);
}

namespace
{
    // The game's C runtime ends the game from a Windows message box, "Runtime Error! R6025 pure virtual function call"
    // for one, and so does a graphics card that can't start. No exception comes of it, so nothing was in the log. If
    // another thread than the main one shows the box, the game even goes on behind it until something waits for that
    // thread. The text and the stack go into the log, with a crash dump. In play the box then comes up as it always
    // did; a test game has nobody to press OK, so it ends there and counts as crashed.
    using BoxA = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
    using BoxW = int(WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT);
    BoxA g_boxA = nullptr;   // Windows' own
    BoxW g_boxW = nullptr;

    void SawBox(const char* text, const char* caption)
    {
        if (std::strcmp(caption, "NVCoop") == 0)   // our own (second_copy.cpp)
            return;
        std::string line = text;
        for (char& c : line)
            if (c == '\r' || c == '\n')
                c = ' ';
        static LONG s_boxes = 0;
        if (InterlockedIncrement(&s_boxes) > 5)
            return;
        LOG_ERROR("CRASH: the message box \"%s\" came up on thread %lu%s: %s", caption, GetCurrentThreadId(),
            g_gameThread && GetThreadId(g_gameThread) == GetCurrentThreadId() ? " (the game's main thread)" : "",
            line.c_str());
        CONTEXT c = {};
        RtlCaptureContext(&c);
        LogStack(&c);
        DumpHere(true);
#ifdef NVCOOP_LAB
        Log::Flush();
        TerminateProcess(GetCurrentProcess(), 0xE0C00001);
#endif
    }

    int WINAPI OnBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
    {
        SawBox(text ? text : "", caption ? caption : "Error");
        return g_boxA(owner, text, caption, type);
    }

    int WINAPI OnBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type)
    {
        char t[1024] = "", c[128] = "Error";
        if (text && !WideCharToMultiByte(CP_UTF8, 0, text, -1, t, sizeof(t), nullptr, nullptr))
            t[sizeof(t) - 1] = 0;
        if (caption && !WideCharToMultiByte(CP_UTF8, 0, caption, -1, c, sizeof(c), nullptr, nullptr))
            c[sizeof(c) - 1] = 0;
        SawBox(t, c);
        return g_boxW(owner, text, caption, type);
    }

    void WatchErrorBoxes()
    {
        static const uint8_t kStart[] = {0x8B, 0xFF, 0x55, 0x8B, 0xEC};   // mov edi,edi; push ebp; mov ebp,esp
        HMODULE user = GetModuleHandleA("user32.dll");
        auto hook = [&](const char* name, const void* to, auto& original) {
            auto at = user ? reinterpret_cast<uintptr_t>(GetProcAddress(user, name)) : 0;
            if (at)
                game::HookStart(at, kStart, sizeof(kStart), to, original);
        };
        hook("MessageBoxA", reinterpret_cast<const void*>(&OnBoxA), g_boxA);
        hook("MessageBoxW", reinterpret_cast<const void*>(&OnBoxW), g_boxW);
        if (!g_boxA || !g_boxW)
            LOG_WARN("Error boxes: Windows' message box isn't as expected (%s); the text of one may be missing in this log",
                g_boxA ? "W" : g_boxW ? "A" : "A and W");
    }
}

void InstallCrashReporter()
{
    g_spare = VirtualAlloc(nullptr, 32 << 20, MEM_RESERVE, PAGE_NOACCESS);
    g_dumpWanted = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    g_dumpDone = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (g_dumpWanted && g_dumpDone)
    {
        if (HANDLE thread = CreateThread(nullptr, 256 * 1024, DumpThread, nullptr, 0, nullptr))
            g_dumpWriter = thread;
        else
            g_dumpWanted = g_dumpDone = nullptr;
    }
    g_previous = g_first = SetUnhandledExceptionFilter(OnCrash);
#ifdef _DEBUG
    _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, OnRuntimeReport);
#endif
    WatchErrorBoxes();
    std::signal(SIGABRT, OnAbort);
    std::set_terminate(OnTerminate);
    _set_invalid_parameter_handler(OnInvalidParameter);
}

void CheckCrashReporter()
{
    LPTOP_LEVEL_EXCEPTION_FILTER current = SetUnhandledExceptionFilter(OnCrash);
    if (current == OnCrash)
        return;
    char whose[96] = "?";
    if (current)
        Describe(reinterpret_cast<uintptr_t>(current), whose, sizeof(whose));
    g_previous = current;
    static LONG s_times = 0;
    if (InterlockedIncrement(&s_times) <= 5)
        LOG_WARN("Something replaced our crash reporter (%s); put it back in front (theirs still runs after ours)", whose);
}
