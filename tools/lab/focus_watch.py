"""Logs who has the focus and the mouse while test games start, load and end. Only watches: sends and changes nothing.

  python focus_watch.py OUT.txt [--seconds N]

One line per change, with the time: the foreground window (its process and what started it), new visible windows of
the games, the loader and consoles, the cursor being trapped (ClipCursor), and a cursor that jumped while nobody had
touched the PC. For each test game it also reads the game's own input state (memory, read only): the mouse movement,
buttons and keys the game got; keys can be the lab's own. Titles are written only for windows of the test games and consoles, never for the person's own.
Every 10 s, how long nobody has touched the PC, so a change can be told from the person's own click.
"""
import argparse
import ctypes
import sys
import time
from ctypes import wintypes

u32 = ctypes.WinDLL("user32", use_last_error=True)
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32.GetForegroundWindow.restype = wintypes.HWND
u32.GetWindow.restype = wintypes.HWND
u32.GetWindow.argtypes = [wintypes.HWND, wintypes.UINT]
u32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
u32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
u32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
u32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
u32.IsWindowVisible.argtypes = [wintypes.HWND]
u32.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
k32.OpenProcess.restype = wintypes.HANDLE
k32.CloseHandle.argtypes = [wintypes.HANDLE]
k32.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                           ctypes.POINTER(wintypes.DWORD)]
k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
u32.SetWinEventHook.restype = wintypes.HANDLE

OURS = ("falloutnv.exe", "nvse_loader.exe", "conhost.exe", "openconsole.exe", "windowsterminal.exe", "cmd.exe",
        "python.exe", "py.exe", "powershell.exe", "pwsh.exe", "werfault.exe", "ssh.exe", "git.exe", "bash.exe")


class Entry(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("usage", wintypes.DWORD), ("pid", wintypes.DWORD),
                ("heap", ctypes.c_void_p), ("module", wintypes.DWORD), ("threads", wintypes.DWORD),
                ("parent", wintypes.DWORD), ("pri", ctypes.c_long), ("flags", wintypes.DWORD),
                ("exe", ctypes.c_wchar * 260)]


class LastInput(ctypes.Structure):
    _fields_ = [("size", wintypes.UINT), ("tick", wintypes.DWORD)]


class GameInput:
    """What one game's input code last read: the mouse (DIMOUSESTATE2) and the held keys."""

    def __init__(self, pid):
        self.h = k32.OpenProcess(0x0410, False, pid)   # query, read memory
        self.mouse = self.shift = self.keys = 0
        self.last = None

    def read(self, at, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t()
        ok = k32.ReadProcessMemory(wintypes.HANDLE(self.h), ctypes.c_void_p(at), buf, size, ctypes.byref(got))
        return buf.raw if ok and got.value == size else None

    def poll(self):
        at = self.read(0x011F35CC, 4)   # OSInputGlobals*
        at = at and int.from_bytes(at, "little")
        state = at and self.read(at + 0x1B24, 20)
        keys = at and self.read(at + 0x18F8, 256)
        if not state or not keys:
            return
        if state != self.last and any(state):
            self.mouse += 1
        self.last = state
        # left Shift (scan code 2A) flickers in every test game with nobody at the PC, so it is counted on its own;
        # which other key it was is not written down
        self.shift += bool(keys[0x2A] & 0x80)
        self.keys += any(k & 0x80 for i, k in enumerate(keys) if i != 0x2A)


def processes():
    """pid -> (exe, parent pid)"""
    snap = k32.CreateToolhelp32Snapshot(2, 0)
    e = Entry(size=ctypes.sizeof(Entry))
    out = {}
    ok = k32.Process32FirstW(wintypes.HANDLE(snap), ctypes.byref(e))
    while ok:
        out[e.pid] = (e.exe, e.parent)
        ok = k32.Process32NextW(wintypes.HANDLE(snap), ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


class Watch:
    def __init__(self, path):
        self.f = open(path, "a", encoding="utf-8")
        self.known, self.copies = {}, {}

    def say(self, text):
        now = time.time()
        line = time.strftime("%H:%M:%S", time.localtime(now)) + f".{int(now * 1000) % 1000:03d}  {text}"
        self.f.write(line + "\n")
        self.f.flush()

    def pid_of(self, hwnd):
        pid = wintypes.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        return pid.value

    def exe(self, pid):
        if pid not in self.known:
            self.known.update(processes())
        return self.known.get(pid, ("?", 0))

    def copy(self, pid):
        """Which test copy a game is: ' pair3/game-a'."""
        if pid not in self.copies:
            h = k32.OpenProcess(0x1000, False, pid)
            buf, n = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
            ok = h and k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n))
            if h:
                k32.CloseHandle(h)
            self.copies[pid] = " " + "/".join(buf.value.split("\\")[-3:-1]) if ok else ""
        return self.copies[pid]

    def chain(self, pid):
        names = []
        for _ in range(4):
            exe, parent = self.exe(pid)
            names.append(f"{exe}({pid}{self.copy(pid) if exe.lower() == 'falloutnv.exe' else ''})")
            if not parent or exe == "?":
                break
            pid = parent
        return " < ".join(names)

    def window(self, hwnd):
        if not hwnd:
            return "none"
        pid = self.pid_of(hwnd)
        cls = ctypes.create_unicode_buffer(128)
        u32.GetClassNameW(hwnd, cls, 128)
        text = f"{hwnd:#x} [{cls.value}]"
        if self.exe(pid)[0].lower() in OURS:
            title = ctypes.create_unicode_buffer(128)
            u32.GetWindowTextW(hwnd, title, 128)
            r = wintypes.RECT()
            u32.GetWindowRect(hwnd, ctypes.byref(r))
            text += (f" \"{title.value}\" at {r.left},{r.top} {r.right - r.left}x{r.bottom - r.top}"
                     f" exstyle {u32.GetWindowLongW(hwnd, -20) & 0xFFFFFFFF:08X}")
        return f"{text} {self.chain(pid)}"

    def untouched(self):
        li = LastInput(ctypes.sizeof(LastInput))
        u32.GetLastInputInfo(ctypes.byref(li))
        return ((k32.GetTickCount() & 0xFFFFFFFF) - li.tick) & 0xFFFFFFFF


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seconds", type=float, default=0)
    args = ap.parse_args()
    u32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    w = Watch(args.out)
    lock = wintypes.DWORD()
    u32.SystemParametersInfoW(0x2000, 0, ctypes.byref(lock), 0)   # SPI_GETFOREGROUNDLOCKTIMEOUT, only read
    w.say(f"watching; Windows refuses the front to background programs for {lock.value} ms after the last input")

    kind = ctypes.WINFUNCTYPE(None, wintypes.HANDLE, wintypes.DWORD, wintypes.HWND, wintypes.LONG, wintypes.LONG,
                              wintypes.DWORD, wintypes.DWORD)

    @kind
    def event(_, ev, hwnd, obj, child, thread, when):
        if ev == 3:
            now = u32.GetForegroundWindow()
            took = "TOOK the front" if now == hwnd else f"asked for the front, which stays with {now or 0:#x}"
            w.say(f"FOREGROUND event {w.window(hwnd)}; {took}; untouched {w.untouched()} ms")

    hook = u32.SetWinEventHook(3, 3, None, event, 0, 0, 0)   # EVENT_SYSTEM_FOREGROUND, out of context
    if not hook:
        sys.exit("no WinEvent hook")

    seen, games = {}, {}

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        pid = w.pid_of(hwnd)
        if seen.get(hwnd) != pid and u32.IsWindowVisible(hwnd):   # Windows uses a closed window's number again
            seen[hwnd] = pid
            if w.exe(pid)[0].lower() == "falloutnv.exe" and pid not in games:
                games[pid] = GameInput(pid)
            if w.exe(pid)[0].lower() in OURS:
                w.say(f"window    {w.window(hwnd)}")
        return True

    msg = wintypes.MSG()
    front, clip, mouse, beat = -1, None, None, 0
    screen = tuple(u32.GetSystemMetrics(i) for i in (76, 77, 78, 79))
    full = (screen[0], screen[1], screen[0] + screen[2], screen[1] + screen[3])
    end = time.time() + args.seconds if args.seconds else None
    while not end or time.time() < end:
        while u32.PeekMessageW(ctypes.byref(msg), None, 0, 0, 1):
            u32.DispatchMessageW(ctypes.byref(msg))
        now = u32.GetForegroundWindow()
        idle = w.untouched()
        if now != front:
            w.say(f"foreground {w.window(now)}; untouched {idle} ms")
            front = now
        u32.EnumWindows(each, 0)
        for h in [h for h in seen if not u32.IsWindow(wintypes.HWND(h))]:
            del seen[h]
        r = wintypes.RECT()
        if u32.GetClipCursor(ctypes.byref(r)):
            c = (r.left, r.top, r.right, r.bottom)
            if c != clip:
                w.say(f"cursor {'free' if c == full else 'TRAPPED in'} {c}")
                clip = c
        p = wintypes.POINT()
        if u32.GetCursorPos(ctypes.byref(p)):
            idle = w.untouched()   # after the position: input in between would look like a move by itself
            if mouse and (p.x, p.y) != mouse and idle > 500:
                w.say(f"CURSOR MOVED {mouse} -> {(p.x, p.y)}, untouched {idle} ms")
            mouse = (p.x, p.y)
        for g in games.values():
            g.poll()
        if time.time() > beat:
            w.say(f"untouched {idle} ms")
            for pid, g in games.items():
                if g.mouse or g.shift or g.keys:
                    w.say(f"INPUT in game {pid}{w.copy(pid)}: mouse changes {g.mouse}, samples with a key "
                          f"down {g.keys}, with left Shift {g.shift}")
                    g.mouse = g.shift = g.keys = 0
            beat = time.time() + 10
            w.known.clear()
        time.sleep(0.02)
    u32.UnhookWinEvent(wintypes.HANDLE(hook))
    w.say("done")


if __name__ == "__main__":
    main()
