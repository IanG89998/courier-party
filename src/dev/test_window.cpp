// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Taken from Sufficingpit29's test hooks (https://github.com/Sufficingpit29/NewVegasCoop, branch pr7-lab) and changed here.
// TestWindow=1, so automated test copies run in the background without taking the screen, the
// keyboard focus or the mouse from whoever is using the PC.

#include "dev/test_window.h"
#include "game/game.h"
#include "log.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace dev
{
    namespace
    {
        decltype(&CreateWindowExA) g_createWindow = nullptr;
        decltype(&ShowWindow) g_showWindow = nullptr;
        decltype(&SetWindowPos) g_setWindowPos = nullptr;
        decltype(&MoveWindow) g_moveWindow = nullptr;
        HWND g_window = nullptr;
        int g_place = 0;   // 0 corner (background), 1 left half, 2 right half (in front, still no focus)

        HWND Layer()
        {
            return g_place ? HWND_TOP : HWND_BOTTOM;
        }

        RECT Wanted(int w, int h)
        {
            RECT work{0, 0, 1920, 1080};
            SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
            if (g_place)
            {
                int half = (work.right - work.left) / 2;
                int left = g_place == 1 ? work.left : work.left + half;
                int hh = half * 9 / 16;
                return RECT{left, work.top, left + half, work.top + hh};
            }
            return RECT{work.right - w, work.bottom - h, work.right, work.bottom};
        }

        bool IsGameWindow(LPCSTR className, LPCSTR title)
        {
            auto has = [](LPCSTR s) { return s && !IS_INTRESOURCE(s) && std::strstr(s, "Fallout") != nullptr; };
            return has(className) || has(title);
        }

        bool Ours(HWND window)
        {
            return window && (window == g_window || GetAncestor(window, GA_ROOT) == g_window);
        }

        // Windows asks this before it makes any window of the thread active or gives it the keyboard, whoever asked for
        // it (the game, Direct3D, another plugin, a message box, a click): always no
        LRESULT CALLBACK RefuseFocus(int code, WPARAM w, LPARAM l)
        {
            if (code == HCBT_ACTIVATE || (code == HCBT_SETFOCUS && w))
            {
                static int s_logged = 0;
                if (s_logged++ < 5)
                {
                    char name[64] = {};
                    GetClassNameA(reinterpret_cast<HWND>(w), name, sizeof(name));
                    LOG_INFO("Test window: refused the focus to a window of ours (%s)", name);
                }
                return 1;
            }
            return CallNextHookEx(nullptr, code, w, l);
        }

        void GuardThisThread()
        {
            static thread_local HHOOK s_hook = nullptr;
            if (s_hook)
                return;
            s_hook = SetWindowsHookExA(WH_CBT, RefuseFocus, nullptr, GetCurrentThreadId());
            if (!s_hook)
                LOG_WARN("Test window: couldn't guard the focus on this thread (error %lu)", GetLastError());
        }

        HWND WINAPI CreateWindowHook(DWORD exStyle, LPCSTR className, LPCSTR title, DWORD style, int x, int y, int w,
            int h, HWND parent, HMENU menu, HINSTANCE instance, LPVOID param)
        {
            GuardThisThread();
            bool game = !parent && IsGameWindow(className, title);
            if (game)
            {
                // bottom-right corner of the main screen's work area (or its half, when shown), no activation on clicks
                if (w > 0 && h > 0 && w != CW_USEDEFAULT)
                {
                    RECT want = Wanted(w, h);
                    x = want.left;
                    y = want.top;
                }
                exStyle |= WS_EX_NOACTIVATE;
                style &= ~WS_VISIBLE;
                style |= WS_DISABLED;   // clicks and the mouse passing over it don't reach the game
            }
            HWND window = g_createWindow(exStyle, className, title, style, x, y, w, h, parent, menu, instance, param);
            if (game && window)
            {
                g_window = window;
                g_showWindow(window, SW_SHOWNOACTIVATE);
                g_setWindowPos(window, Layer(), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                LOG_INFO("Test window: the game's window opened in the background (%d x %d at %d, %d)", w, h, x, y);
                // the game pauses when it isn't the active window, and a test copy never is: no frame would run
                // to turn this on from there. The INI files are read by now, so they won't set it back
                game::RunInBackground(true);
            }
            return window;
        }

        BOOL WINAPI ShowWindowHook(HWND window, int cmd)
        {
            if (Ours(window) && cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINNOACTIVE)
                cmd = SW_SHOWNOACTIVATE;
            return g_showWindow(window, cmd);
        }

        BOOL WINAPI SetWindowPosHook(HWND window, HWND after, int x, int y, int w, int h, UINT flags)
        {
            if (Ours(window))
            {
                flags |= SWP_NOACTIVATE;
                if (after == HWND_TOP || after == HWND_TOPMOST)
                    after = Layer();
                if (window == g_window && !(flags & SWP_NOSIZE))   // the game makes it as big as its picture
                {
                    RECT want = Wanted(640, 360);
                    x = want.left;
                    y = want.top;
                    w = want.right - want.left;
                    h = want.bottom - want.top;
                    flags &= ~SWP_NOMOVE;
                }
            }
            return g_setWindowPos(window, after, x, y, w, h, flags);
        }

        BOOL WINAPI MoveWindowHook(HWND window, int x, int y, int w, int h, BOOL repaint)
        {
            if (window != g_window)
                return g_moveWindow(window, x, y, w, h, repaint);
            return SetWindowPosHook(window, Layer(), x, y, w, h, repaint ? 0 : SWP_NOREDRAW);
        }

        // calls a test copy never makes, whichever DLL asks (user32's own code is replaced, in this process only)
        BOOL WINAPI NoWindow(HWND) { return TRUE; }                    // SetForegroundWindow, BringWindowToTop
        HWND WINAPI NoFocus(HWND) { return nullptr; }                  // SetActiveWindow, SetFocus
        void WINAPI NoSwitch(HWND, BOOL) {}                            // SwitchToThisWindow
        BOOL WINAPI NoClip(const RECT*) { return TRUE; }               // ClipCursor: never trap the mouse
        BOOL WINAPI NoMove(int, int) { return TRUE; }                  // SetCursorPos: never move the mouse
        UINT WINAPI NoSend(UINT count, LPINPUT, int) { return count; } // SendInput: never type into the person's window
        DWORD WINAPI NoPad(DWORD, void*) { return ERROR_DEVICE_NOT_CONNECTED; }   // XInputGetState

        bool Replace(const char* function, void* replacement)
        {
            auto* code = reinterpret_cast<uint8_t*>(GetProcAddress(GetModuleHandleA("USER32.dll"), function));
            DWORD old = 0;
            if (!code || !VirtualProtect(code, 5, PAGE_EXECUTE_READWRITE, &old))
            {
                LOG_WARN("Test window: couldn't replace %s", function);
                return false;
            }
            int32_t jump = static_cast<int32_t>(reinterpret_cast<uintptr_t>(replacement) - reinterpret_cast<uintptr_t>(code) - 5);
            code[0] = 0xE9;
            std::memcpy(code + 1, &jump, sizeof(jump));
            VirtualProtect(code, 5, old, &old);
            FlushInstructionCache(GetCurrentProcess(), code, 5);
            return true;
        }

        void* PatchImport(const char* dll, const char* function, void* replacement)
        {
            auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleA(nullptr));
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            void* target = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA(dll), function));
            if (!dir.VirtualAddress || !target)
                return nullptr;
            for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp)
            {
                if (_stricmp(reinterpret_cast<const char*>(base + imp->Name), dll) != 0)
                    continue;
                for (auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk); thunk->u1.Function;
                     ++thunk)
                {
                    if (reinterpret_cast<void*>(thunk->u1.Function) != target)
                        continue;
                    DWORD old;
                    VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                    thunk->u1.Function = reinterpret_cast<uintptr_t>(replacement);
                    VirtualProtect(&thunk->u1.Function, sizeof(void*), old, &old);
                    return target;
                }
            }
            return nullptr;
        }

        template <class T>
        void Hook(const char* name, T& original, void* replacement, int& missing)
        {
            original = reinterpret_cast<T>(PatchImport("USER32.dll", name, replacement));
            if (!original)
            {
                original = reinterpret_cast<T>(GetProcAddress(GetModuleHandleA("USER32.dll"), name));
                ++missing;
                LOG_DEBUG("Test window: the game doesn't import %s", name);
            }
        }
    }

    namespace
    {
        // other visible top-level windows of this game (DXVK's D3DProxyWindow): move them off-screen, behind everything
        BOOL CALLBACK HideStrayWindow(HWND window, LPARAM)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            if (pid != GetCurrentProcessId() || window == g_window || !IsWindowVisible(window) || GetWindow(window, GW_OWNER))
                return TRUE;
            RECT r;
            if (GetWindowRect(window, &r) && r.left > -30000)
            {
                g_setWindowPos(window, HWND_BOTTOM, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                char title[64] = {};
                GetWindowTextA(window, title, sizeof(title));
                static int s_logged = 0;
                if (s_logged++ < 5)
                    LOG_INFO("Test window: moved a stray game window off-screen (\"%s\")", title);
            }
            return TRUE;
        }
    }

    namespace
    {
        // The game draws into a window of its own inside its main window, as large as its picture (iSize W and H), so a
        // small main window showed only the picture's top left corner. Direct3D scales each frame to that inner window:
        // it is made to fit, in the picture's own shape. What the game draws, and its screenshots, stay as they are.
        void ShowWholePicture()
        {
            HWND inner = GetWindow(g_window, GW_CHILD);
            RECT room, r;
            if (!inner || !GetClientRect(g_window, &room) || !GetWindowRect(inner, &r) || room.right < 1 || room.bottom < 1)
                return;
            static SIZE s_picture{}, s_set{};
            const SIZE now{r.right - r.left, r.bottom - r.top};
            if (now.cx != s_set.cx || now.cy != s_set.cy)
                s_picture = now;   // the game's own size for it
            if (s_picture.cx < 1 || s_picture.cy < 1)
                return;
            SIZE fit{room.right, MulDiv(room.right, s_picture.cy, s_picture.cx)};
            if (fit.cy > room.bottom)
                fit = SIZE{MulDiv(room.bottom, s_picture.cx, s_picture.cy), room.bottom};
            if (now.cx == fit.cx && now.cy == fit.cy)
                return;
            s_set = fit;
            g_setWindowPos(inner, nullptr, (room.right - fit.cx) / 2, (room.bottom - fit.cy) / 2, fit.cx, fit.cy,
                SWP_NOZORDER | SWP_NOACTIVATE);
            static int s_logged = 0;
            if (s_logged++ < 3)
                LOG_INFO("Test window: the whole picture (%ld x %ld) is shown at %ld x %ld", s_picture.cx, s_picture.cy,
                    fit.cx, fit.cy);
        }
    }

    void KeepTestWindowAside()
    {
        static uint32_t s_nextStray = 0;
        if (g_place == 0 && static_cast<int32_t>(GetTickCount() - s_nextStray) >= 0)
        {
            s_nextStray = GetTickCount() + 1000;
            EnumWindows(HideStrayWindow, 0);
        }
        // nobody plays a test copy, so the game's idle "vanity" camera would start and orbit the view: stop it
        constexpr uintptr_t kVanityOn = 0x011E07B8;          // decomp: PlayerCharacter_IsVanityMode returns this
        constexpr uintptr_t kStopVanityMode = 0x009500A0;    // decomp: PlayerCharacter_StopVanityMode
        if (*reinterpret_cast<volatile bool*>(kVanityOn))
        {
            reinterpret_cast<void(__cdecl*)()>(kStopVanityMode)();
            static int s_logged = 0;
            if (s_logged++ < 3)
                LOG_INFO("Test window: stopped the idle vanity camera");
        }
        static uint32_t s_next = 0;
        uint32_t now = GetTickCount();
        if (!g_window || static_cast<int32_t>(now - s_next) < 0)
            return;
        s_next = now + 250;
        RECT want = Wanted(640, 360);
        const int kW = want.right - want.left, kH = want.bottom - want.top;
        RECT r;
        if (!GetWindowRect(g_window, &r))
            return;
        bool placed = r.left == want.left && r.top == want.top && r.right == want.right && r.bottom == want.bottom;
        LONG style = GetWindowLongA(g_window, GWL_STYLE);
        if (placed && !(style & WS_POPUP) && (style & WS_CAPTION))
            ;   // already in place
        else
        {
            // a captioned window, so the person at the PC can see it is a test copy and move it if they want
            SetWindowLongA(g_window, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPED | WS_CAPTION | WS_VISIBLE);
            g_setWindowPos(g_window, Layer(), want.left, want.top, kW, kH,
                SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
            static int s_logged = 0;
            if (s_logged++ < 3)
                LOG_INFO("Test window: put back in the corner (%d x %d) after something resized it", kW, kH);
        }
        ShowWholePicture();
    }

    void InstallTestWindow(int place)
    {
        g_place = place;
        int missing = 0;
        Hook("CreateWindowExA", g_createWindow, reinterpret_cast<void*>(CreateWindowHook), missing);
        Hook("ShowWindow", g_showWindow, reinterpret_cast<void*>(ShowWindowHook), missing);
        Hook("SetWindowPos", g_setWindowPos, reinterpret_cast<void*>(SetWindowPosHook), missing);
        Hook("MoveWindow", g_moveWindow, reinterpret_cast<void*>(MoveWindowHook), missing);
        GuardThisThread();
        int replaced = Replace("SetForegroundWindow", reinterpret_cast<void*>(NoWindow)) +
            Replace("BringWindowToTop", reinterpret_cast<void*>(NoWindow)) +
            Replace("SetActiveWindow", reinterpret_cast<void*>(NoFocus)) +
            Replace("SetFocus", reinterpret_cast<void*>(NoFocus)) +
            Replace("SwitchToThisWindow", reinterpret_cast<void*>(NoSwitch)) +
            Replace("ClipCursor", reinterpret_cast<void*>(NoClip)) +
            Replace("SetCursorPos", reinterpret_cast<void*>(NoMove)) +
            Replace("SendInput", reinterpret_cast<void*>(NoSend));
        bool pad = PatchImport("XINPUT1_3.dll", "XInputGetState", reinterpret_cast<void*>(NoPad)) != nullptr;
        LOG_INFO("Test window: on (background window; %d of 4 window calls not imported, %d of 8 focus and mouse calls "
            "replaced, controller %s)", missing, replaced, pad ? "unplugged" : "NOT found in the game's imports");
    }
}
