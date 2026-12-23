"""Spectate mode: one window with a live picture of every test game running on this PC, a row of host and friend per
pair. Open it to watch, close it to stop. Click a picture to enlarge it, click again to go back.

    pythonw spectate.pyw [--root <test folder>] [--shortcut]

The pictures are Windows' own window thumbnails (DWM), so nothing is captured or recorded. The games' windows are only
looked up: nothing is moved, resized, activated or sent to them, and clicks stay in this window. --shortcut writes
Spectate.lnk into the root, to double-click, and exits.

Another PC's test games are shown too, as a video over SSH (spectate_remote.py there), when the root has a
spectate-remote.json: {"name": "shown name", "command": ["ssh", "-o", "ServerAliveInterval=5", "-o",
"ServerAliveCountMax=6", "host", "python", "...spectate_remote.py", "relay"]}. The 30 s are the other side's SILENCE.
It needs ffmpeg on the PATH here. The video starts with this window and ends with it.
"""
import argparse
import ctypes
import json
import re
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk
from ctypes import wintypes
from pathlib import Path

TITLE = "Test games (spectate)"
GAME_CLASS = "Fallout: New Vegas"   # the game's main window; DXVK's D3DProxyWindow has another class
COPIES = {"a": "host", "b": "friend"}
GAP, LABEL = 8, 24
VIDEO_W, VIDEO_H = 1280, 720   # the remote PC's video: two pairs, a row each, host left and friend right
BACK, EMPTY, TEXT, DIM = "#16181c", "#0c0d0f", "#e8e8e8", "#8a9099"

user32, dwmapi, gdi32 = ctypes.WinDLL("user32"), ctypes.WinDLL("dwmapi"), ctypes.WinDLL("gdi32")
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
ENUM = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


class Properties(ctypes.Structure):   # DWM_THUMBNAIL_PROPERTIES
    _fields_ = [("flags", wintypes.DWORD), ("dest", wintypes.RECT), ("source", wintypes.RECT),
                ("opacity", ctypes.c_ubyte), ("visible", wintypes.BOOL), ("client_only", wintypes.BOOL)]


user32.EnumWindows.argtypes = [ENUM, wintypes.LPARAM]
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.IsIconic.argtypes = [wintypes.HWND]
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                                ctypes.POINTER(wintypes.DWORD)]
dwmapi.DwmRegisterThumbnail.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.POINTER(ctypes.c_void_p)]
dwmapi.DwmUpdateThumbnailProperties.argtypes = [ctypes.c_void_p, ctypes.POINTER(Properties)]
dwmapi.DwmUnregisterThumbnail.argtypes = [ctypes.c_void_p]
user32.GetDC.argtypes, user32.GetDC.restype = [wintypes.HWND], wintypes.HDC
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
gdi32.CreateCompatibleDC.argtypes, gdi32.CreateCompatibleDC.restype = [wintypes.HDC], wintypes.HDC
gdi32.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p),
                                   wintypes.HANDLE, wintypes.DWORD]
gdi32.CreateDIBSection.restype = wintypes.HBITMAP
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
gdi32.SetStretchBltMode.argtypes = [wintypes.HDC, ctypes.c_int]
gdi32.StretchBlt.argtypes = [wintypes.HDC] + [ctypes.c_int] * 4 + [wintypes.HDC] + [ctypes.c_int] * 4 + [wintypes.DWORD]


def process_image(pid):
    handle = kernel32.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return ""
    try:
        buf, size = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
        return buf.value if kernel32.QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(size)) else ""
    finally:
        kernel32.CloseHandle(handle)


def copy_of(image, root):
    """(pair, "a" or "b") for a test copy's FalloutNV.exe under root, None for any other program."""
    m = re.fullmatch(re.escape(str(root).rstrip("\\/")) + r"\\(?:pair(\d+)\\)?game-([ab])\\FalloutNV\.exe", image, re.I)
    return (int(m[1] or 1), m[2].lower()) if m else None


def running_games(root):
    """{(pair, copy): window} of the test games running now."""
    found = {}

    @ENUM
    def each(hwnd, _):
        name = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(hwnd, name, 64)
        if name.value == GAME_CLASS and user32.IsWindowVisible(hwnd):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
            key = copy_of(process_image(pid.value), root)
            if key:
                found.setdefault(key, hwnd)
        return True

    user32.EnumWindows(each, 0)
    return found


def test_name(root, pair):
    """The scenario of the pair's newest run folder (runs/<date>-<time>-<scenario>-<number>), made before its games."""
    runs = root / "runs" if pair == 1 else root / f"pair{pair}" / "runs"
    try:
        newest = max((p.name for p in runs.iterdir() if re.match(r"\d{8}-\d{6}-", p.name)), default="")
    except OSError:
        return ""
    m = re.match(r"\d{8}-\d{6}-(.+?)-\d+(-again\d+)?$", newest)
    return m[1] if m else newest


def grid(pairs, width, height):
    """{(pair, copy): (x, y, w, h)}: every pair's host and friend side by side, as large as fits at 16:9."""
    best = (0, 1)
    for across in range(1, len(pairs) + 1):
        down = -(-len(pairs) // across)
        w = min((width - GAP) / (2 * across) - GAP, ((height - GAP) / down - GAP - LABEL) * 16 / 9)
        best = max(best, (w, across))
    w, across = max(int(best[0]), 16), best[1]
    h = w * 9 // 16
    down = -(-len(pairs) // across)
    left = (width - 2 * across * (w + GAP) + GAP) // 2
    top = max((height - down * (h + LABEL + GAP) + GAP) // 2, 0)
    return {(pair, copy): (left + (2 * (i % across) + side) * (w + GAP),
                           top + i // across * (h + LABEL + GAP) + LABEL, w, h)
            for i, pair in enumerate(pairs) for side, copy in enumerate("ab")}


def fit(box, width, height):
    """The largest rectangle of the source's shape in the middle of box."""
    x, y, w, h = box
    scale = min(w / max(width, 1), h / max(height, 1))
    fw, fh = int(width * scale), int(height * scale)
    return x + (w - fw) // 2, y + (h - fh) // 2, fw, fh


class Remote:
    """Another PC's test games: runs the command that sends them, decodes the video, keeps the newest picture."""

    def __init__(self, name, command):
        self.name, self.command = name, command
        self.games, self.note, self.frame, self.count = {}, "connecting", None, 0
        self.closed, self.process, self.decoder, self.end = False, None, None, ""
        self.heard = time.monotonic()
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while not self.closed:
            self.end = "no connection"
            try:
                self.connect()
            except (OSError, ValueError, struct.error):
                pass
            self.stop()
            self.games, self.frame = {}, None
            if not self.closed:
                self.note = f"{self.end}, trying again"
                time.sleep(10)

    def connect(self):
        hidden = {"creationflags": 0x08000000, "stderr": subprocess.DEVNULL}
        self.process = p = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, **hidden)
        self.decoder = d = subprocess.Popen(
            ["ffmpeg", "-loglevel", "quiet", "-fflags", "nobuffer", "-flags", "low_delay", "-probesize", "100000",
             "-threads", "1", "-f", "h264", "-i", "-", "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "bgr0",
             "-"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, **hidden)
        threading.Thread(target=self.beat, args=(p,), daemon=True).start()
        threading.Thread(target=self.pictures, args=(d,), daemon=True).start()
        while True:
            kind, length = struct.unpack("<cI", p.stdout.read(5))
            data = p.stdout.read(length)
            self.heard = time.monotonic()
            if kind == b"V":
                d.stdin.write(data)
                d.stdin.flush()
            elif kind == b"J":
                state = json.loads(data)
                self.end = state.get("end", self.end)
                self.games = {(int(key[:-1]), key[-1]): test for key, test in state["games"].items()}
                self.note = state["note"] or ("" if self.games else "no test games are running")
                if state["note"] or not self.games:
                    self.frame = None

    def beat(self, p):
        """A sign of life every 2 s: the other PC stops by itself when they end."""
        try:
            while p.poll() is None:
                p.stdin.write(b".")
                p.stdin.flush()
                time.sleep(2)
        except OSError:
            pass

    def pictures(self, d):
        size = VIDEO_W * VIDEO_H * 4
        while True:
            frame = d.stdout.read(size)
            if len(frame) < size:
                return
            self.frame, self.count = frame, self.count + 1

    def stop(self):
        for p in (self.process, self.decoder):
            if p:
                p.kill()

    def close(self):
        self.closed = True
        self.stop()


class Painter:
    """Draws parts of a remote picture into a window."""

    def __init__(self, hwnd):
        self.hwnd, self.memory, self.bits = hwnd, gdi32.CreateCompatibleDC(None), ctypes.c_void_p()
        header = struct.pack("<IiiHHIIiiII", 40, VIDEO_W, -VIDEO_H, 1, 32, 0, 0, 0, 0, 0, 0)
        gdi32.SelectObject(self.memory, gdi32.CreateDIBSection(None, header, 0, ctypes.byref(self.bits), None, 0))

    def paint(self, frame, parts):
        """parts: (where in the window, (x, y) in the picture) for each tile."""
        ctypes.memmove(self.bits, frame, len(frame))
        dc = user32.GetDC(self.hwnd)
        gdi32.SetStretchBltMode(dc, 4)   # HALFTONE: smooth
        for (x, y, w, h), (sx, sy) in parts:
            gdi32.StretchBlt(dc, x, y, w, h, self.memory, sx, sy, VIDEO_W // 2, VIDEO_H // 2, 0x00CC0020)
        user32.ReleaseDC(self.hwnd, dc)


class Viewer:
    """games: {((place, pair), copy): window}; place is "" for this PC, else the remote's name (and window None)."""

    def __init__(self, root_folder, window, remote=None):
        self.root, self.window, self.remote = root_folder, window, remote
        self.games, self.names, self.thumbs, self.tiles, self.large = {}, {}, {}, {}, None
        self.note, self.painted = "", None
        self.canvas = tk.Canvas(window, bg=BACK, highlightthickness=0)
        self.canvas.pack(fill="both", expand=True)
        self.canvas.bind("<Configure>", lambda e: self.draw())
        self.canvas.bind("<Button-1>", self.click)
        window.update_idletasks()
        self.hwnd = int(window.wm_frame(), 16)   # thumbnails need the top-level window, not Tk's inner one
        self.painter = Painter(self.canvas.winfo_id()) if remote else None
        self.look()
        if remote:
            self.show_video()

    def look(self):
        """Every 2 s: which games run. Draws only when that changed."""
        self.window.after(2000, self.look)
        if user32.IsIconic(self.hwnd):
            return
        games = {(("", pair), copy): hwnd for (pair, copy), hwnd in running_games(self.root).items()}
        far = dict(self.remote.games) if self.remote else {}
        games.update({((self.remote.name, pair), copy): None for pair, copy in far})
        note = f"{self.remote.name}: {self.remote.note}" if self.remote and self.remote.note else ""
        if self.remote and not note and time.monotonic() - self.remote.heard > 5:   # it reports every 2 s
            note = f"{self.remote.name}: the connection is stalled, the picture stands still"
        if games != self.games or note != self.note:   # a run's folder is made before its games: names change with them
            self.names = {unit: test_name(self.root, unit[1]) for unit, _ in games if not unit[0]}
            self.names.update({(self.remote.name, pair): test for (pair, _), test in far.items()})
            self.games, self.note = games, note
            self.draw()

    def show_video(self):
        """The remote's newest picture, if there is a new one."""
        self.window.after(33, self.show_video)
        frame = self.remote.frame
        if frame is None or frame is self.painted or user32.IsIconic(self.hwnd):
            return
        self.painted = frame
        self.painter.paint(frame, [
            (fit(box, VIDEO_W, VIDEO_H), ((copy == "b") * VIDEO_W // 2, (unit[1] - 1) * VIDEO_H // 2))
            for (unit, copy), box in self.tiles.items() if unit[0] and (unit, copy) in self.games and unit[1] <= 2])

    def click(self, event):
        hit = next((k for k, (x, y, w, h) in self.tiles.items()
                    if x <= event.x < x + w and y - LABEL <= event.y < y + h), None)
        self.large = None if self.large else hit if hit in self.games else None
        self.draw()

    def draw(self):
        for key, (source, thumb) in list(self.thumbs.items()):
            if self.games.get(key) != source:
                dwmapi.DwmUnregisterThumbnail(thumb)
                del self.thumbs[key]
        if self.large not in self.games:
            self.large = None
        c, width, height = self.canvas, self.canvas.winfo_width(), self.canvas.winfo_height()
        c.delete("all")
        self.painted = None
        if self.note:
            height -= LABEL
            c.create_text(GAP, height + LABEL // 2 - 2, anchor="w", text=self.note, fill=DIM, font=("Segoe UI", -14))
        pairs = sorted({unit for unit, _ in self.games})
        if self.large:
            self.tiles = {self.large: (GAP, LABEL, width - 2 * GAP, height - LABEL - GAP)}
        else:
            self.tiles = grid(pairs, width, height) if pairs else {}
        if not pairs:
            c.create_text(width // 2, height // 2, text="No test games are running on this PC.", fill=TEXT,
                          font=("Segoe UI", -22))
        for key, box in self.tiles.items():
            self.draw_tile(key, *box)
        for key, (_, thumb) in self.thumbs.items():
            if key not in self.tiles:
                dwmapi.DwmUpdateThumbnailProperties(thumb, ctypes.byref(Properties(flags=0x8, visible=False)))

    def draw_tile(self, key, x, y, w, h):
        unit, copy = key
        place, pair = unit
        c = self.canvas
        c.create_rectangle(x, y, x + w, y + h, fill=EMPTY, width=0)
        c.create_text(x + 2, y - LABEL // 2, anchor="w", fill=TEXT, font=("Segoe UI", -14),
                      text=f"{place + ' pair' if place else 'Pair'} {pair} {COPIES[copy]}: "
                           f"{self.names.get(unit) or 'unknown test'}")
        source = self.games.get(key)
        if key not in self.games:
            c.create_text(x + w // 2, y + h // 2, text="not running", fill=DIM, font=("Segoe UI", -14))
            return
        if place:   # show_video draws over this
            c.create_text(x + w // 2, y + h // 2, text="no picture" if self.note else "waiting for the picture", fill=DIM,
                          font=("Segoe UI", -14))
            return
        if key not in self.thumbs:
            thumb = ctypes.c_void_p()
            if dwmapi.DwmRegisterThumbnail(self.hwnd, source, ctypes.byref(thumb)):
                c.create_text(x + w // 2, y + h // 2, text="no picture", fill=DIM, font=("Segoe UI", -14))
                return
            self.thumbs[key] = source, thumb
        size = wintypes.RECT()
        user32.GetClientRect(source, ctypes.byref(size))
        fx, fy, fw, fh = fit((x, y, w, h), size.right or 16, size.bottom or 9)
        dwmapi.DwmUpdateThumbnailProperties(self.thumbs[key][1], ctypes.byref(Properties(
            flags=0x1 | 0x8 | 0x10, dest=wintypes.RECT(fx, fy, fx + fw, fy + fh), visible=True, client_only=True)))


def write_shortcut(root):
    link = root / "Spectate.lnk"
    pythonw = Path(sys.executable).with_name("pythonw.exe")
    arguments = f'"{Path(__file__).resolve()}" --root "{root}"'

    def quote(s):
        return "'" + str(s).replace("'", "''") + "'"

    script = (f"$s = (New-Object -ComObject WScript.Shell).CreateShortcut({quote(link)}); "
              f"$s.TargetPath = {quote(pythonw)}; $s.Arguments = {quote(arguments)}; "
              f"$s.WorkingDirectory = {quote(root)}; $s.IconLocation = 'imageres.dll,18'; "
              "$s.Description = 'Watch the running test games'; $s.Save()")
    subprocess.run(["powershell", "-NoProfile", "-Command", script], check=True)
    print(link)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--root", type=Path, default=Path("D:/nvcoop-test"))
    p.add_argument("--shortcut", action="store_true", help="write Spectate.lnk into the root and exit")
    args = p.parse_args()
    if args.shortcut:
        return write_shortcut(args.root)
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))   # real pixels on every screen, as DWM counts them
    already = user32.FindWindowW(None, TITLE)
    if already:   # opened twice: show the one that is open
        user32.ShowWindow(already, 9)
        user32.SetForegroundWindow(already)
        return None
    window = tk.Tk()
    window.title(TITLE)
    window.configure(bg=BACK)
    window.minsize(480, 200)
    window.geometry("1600x720")
    remote, settings = None, args.root / "spectate-remote.json"
    if settings.exists():
        remote = Remote(**json.loads(settings.read_text(encoding="utf-8")))
    Viewer(args.root, window, remote)
    window.mainloop()
    if remote:
        remote.close()
    return None


if __name__ == "__main__":
    main()
