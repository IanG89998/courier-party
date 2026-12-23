"""The other PC's half of spectate mode: its test games as one 1280x720 video, for spectate.pyw --remote.

    python spectate_remote.py relay     started over SSH by the viewer; starts the task below and passes the video on
    pythonw spectate_remote.py helper   run by the task NVCoopSpectate in the signed-in session
    python spectate_remote.py setup     makes that task (on demand only), once

Nothing runs until a viewer connects, and everything ends within seconds of the viewer closing or crashing, and about
30 seconds after losing the network. The helper shows the games' window thumbnails in one window of its own, at the
back and never active, and ffmpeg records only that window, on the graphics chip's encoder. The games' windows are
only looked up.

The relay's output is a row of messages: one letter, the length (4 bytes), then V a piece of H.264 video, or J what is
known: {"games": {"1a": "test name"}, "note": "why there is no picture"}, with "end": "why" when it gives up.
"""
import ctypes
import json
import os
import struct
import subprocess
import sys
import threading
import time
from ctypes import wintypes
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("SPECTATE_ROOT", "C:/nvcoop-test"))
ENCODER = os.environ.get("SPECTATE_ENCODER", "h264_qsv")
PIPE = r"\\.\pipe\nvcoop-spectate"
TASK = "NVCoopSpectate"
CONSOLE_TASK = "NVCoopConsole"   # the lab's own task: moves the signed-in session from remote desktop to the PC's screen
RATE, WIDTH, HEIGHT = 15, 1280, 720
SILENCE = 30   # seconds without a sign of life from the viewer: longer than a short stall of the network


def message(kind, data):
    return kind + struct.pack("<I", len(data)) + data


def on_console():
    found = subprocess.run(["query", "session", os.environ["USERNAME"]], capture_output=True, text=True).stdout
    return any(line.lstrip(" >").startswith("console") for line in found.splitlines())


def to_console():
    """After remote desktop the session has no screen to record: move it back, as every batch does. Only when a viewer
    connects, so an open viewer never throws anyone out of remote desktop."""
    if on_console():
        return
    subprocess.run(["schtasks", "/run", "/tn", CONSOLE_TASK], stdout=subprocess.DEVNULL)
    end = time.monotonic() + 8
    while time.monotonic() < end and not on_console():
        time.sleep(0.5)


def relay():
    """Pipe to stdout. The viewer sends a byte every 2 s; without one for 30 s, or when SSH ends, this ends."""
    heard = [time.monotonic()]

    def listen():
        while os.read(0, 64):
            heard[0] = time.monotonic()
        os._exit(0)

    def watch():
        while time.monotonic() - heard[0] < SILENCE:
            time.sleep(1)
        os._exit(0)

    for job in (listen, watch):
        threading.Thread(target=job, daemon=True).start()
    if "--no-task" not in sys.argv:
        to_console()
        subprocess.run(["schtasks", "/run", "/tn", TASK], stdout=subprocess.DEVNULL, check=True)
    end = time.monotonic() + 15
    while True:
        try:
            pipe = open(PIPE, "rb", buffering=0)
            break
        except OSError:
            if time.monotonic() > end:   # the pipe is there but taken, or it is not there
                taken = PIPE.rsplit("\\", 1)[1] in os.listdir("\\\\.\\pipe\\")
                os.write(1, message(b"J", json.dumps({"games": {}, "note": "", "end": "another viewer is open"
                                                      if taken else "nobody is signed in there"}).encode()))
                os._exit(1)
            time.sleep(0.2)
    while True:
        data = pipe.read(65536)
        if not data:
            os._exit(0)
        while data:
            data = data[os.write(1, data):]


class Output:
    """The pipe's writing end. A write fails when the relay is gone: then the helper ends."""

    def __init__(self):
        k = ctypes.WinDLL("kernel32", use_last_error=True)
        k.CreateNamedPipeW.restype = wintypes.HANDLE
        k.CreateNamedPipeW.argtypes = [wintypes.LPCWSTR] + [wintypes.DWORD] * 6 + [ctypes.c_void_p]
        k.ConnectNamedPipe.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
        k.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_char_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
                                ctypes.c_void_p]
        self.k, self.lock = k, threading.Lock()
        self.last = time.monotonic()
        # outbound, first instance only, local clients only
        self.h = k.CreateNamedPipeW(PIPE, 0x2 | 0x80000, 0x8, 1, 1 << 18, 0, 0, None)
        if self.h == wintypes.HANDLE(-1).value:
            os._exit(1)   # another helper is running
        threading.Thread(target=self.watch, daemon=True).start()
        k.ConnectNamedPipe(self.h, None)

    def watch(self):
        """A relay that stopped reading blocks the write: end then too. Also when none ever connects."""
        while time.monotonic() - self.last < SILENCE:
            time.sleep(1)
        os._exit(0)

    def send(self, kind, data):
        data, done = message(kind, data), wintypes.DWORD()
        with self.lock:
            if not self.k.WriteFile(self.h, data, len(data), ctypes.byref(done), None):
                os._exit(0)
            self.last = time.monotonic()


def end_children_with_me():
    """Windows ends ffmpeg together with this process, however this one ends (a job that kills when closed)."""
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateJobObjectW.restype = k.GetCurrentProcess.restype = wintypes.HANDLE
    k.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    k.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    job = k.CreateJobObjectW(None, None)
    info = (ctypes.c_byte * 144)()   # JOBOBJECT_EXTENDED_LIMIT_INFORMATION (64-bit)
    struct.pack_into("<I", info, 16, 0x2000)   # KILL_ON_JOB_CLOSE
    if not k.SetInformationJobObject(job, 9, info, 144) or not k.AssignProcessToJobObject(job, k.GetCurrentProcess()):
        sys.exit("no job object")
    return job   # never closed by us


def screen_locked():
    """Windows' own flag for this session: 0 is locked, 1 is unlocked."""
    wts = ctypes.WinDLL("wtsapi32")
    wts.WTSQuerySessionInformationW.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.c_int,
                                                ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(wintypes.DWORD)]
    wts.WTSFreeMemory.argtypes = [ctypes.c_void_p]
    data, size = ctypes.c_void_p(), wintypes.DWORD()
    if not wts.WTSQuerySessionInformationW(None, 0xFFFFFFFF, 25, ctypes.byref(data), ctypes.byref(size)):
        return False
    flags = struct.unpack_from("<i", ctypes.string_at(data, 20), 16)[0]   # WTSINFOEX: level, then id, state, flags
    wts.WTSFreeMemory(data)
    return flags == 0


def helper():
    import tkinter as tk
    end_children_with_me()
    out = Output()
    loader = SourceFileLoader("spectate", str(HERE / "spectate.pyw"))
    spectate = module_from_spec(spec_from_loader("spectate", loader))
    loader.exec_module(spectate)
    user32, kernel32 = spectate.user32, ctypes.WinDLL("kernel32")
    kernel32.SetPriorityClass.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    user32.SetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int, ctypes.c_long]
    user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND] + [ctypes.c_int] * 4 + [wintypes.UINT]
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    # The screen stays on while someone watches (a request of this program that ends with it, not a setting).
    kernel32.SetThreadExecutionState(ctypes.c_uint(0x80000000 | 0x2 | 0x1))
    # That alone leaves a screen that is already off as it is, and then nothing can be captured: once more turns it on.
    kernel32.SetThreadExecutionState(ctypes.c_uint(0x2 | 0x1))
    window = tk.Tk()
    window.title("Test games (stream)")
    window.configure(bg="black")
    window.geometry(f"{WIDTH}x{HEIGHT}+-9000+-9000")
    window.overrideredirect(True)   # mapped like this Tk never asks for the front
    window.update()
    hwnd = int(window.wm_frame(), 16)
    user32.ShowWindow(hwnd, 0)
    user32.SetWindowLongW(hwnd, -20, 0)   # not a tool window: those can't be captured
    user32.SetWindowPos(hwnd, 1, 0, 0, WIDTH, HEIGHT, 0x10 | 0x40)   # at the back, shown, not activated
    state = {"thumbs": {}, "ffmpeg": None}

    def record():
        p = subprocess.Popen(
            [os.environ.get("SPECTATE_FFMPEG", str(HERE / "ffmpeg.exe")), "-hide_banner", "-loglevel", "error", "-f",
             "lavfi", "-i", f"gfxcapture=hwnd={hwnd}:max_framerate={RATE}:capture_cursor=0:width={WIDTH}"
             f":height={HEIGHT},hwdownload,format=bgra,format=nv12", "-c:v", ENCODER, "-b:v", "4M", "-maxrate", "5M", "-bufsize", "2M",
             "-g", str(2 * RATE), "-bf", "0", "-flush_packets", "1", "-f", "h264", "-"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=open(HERE / "stream-errors.txt", "w"),
            creationflags=0x08000000 | 0x20)   # no console, normal priority (see pump)
        state["ffmpeg"] = p

        def pump():
            """Below normal once the first picture is there: the games go first. From the start, on a busy PC, the
            capture gives up before it has begun."""
            first = True
            while True:
                data = p.stdout.read1(65536)
                if not data:
                    return
                if first:
                    first = False
                    kernel32.SetPriorityClass(int(p._handle), 0x4000)
                out.send(b"V", data)

        threading.Thread(target=pump, daemon=True).start()

    def look():
        window.after(2000, look)
        locked = screen_locked()
        games = spectate.running_games(ROOT)
        for key, (source, thumb) in list(state["thumbs"].items()):
            if games.get(key) != source:
                spectate.dwmapi.DwmUnregisterThumbnail(thumb)
                del state["thumbs"][key]
        for (pair, copy), source in games.items():
            if (pair, copy) in state["thumbs"] or pair > 2:
                continue
            thumb = ctypes.c_void_p()
            if spectate.dwmapi.DwmRegisterThumbnail(hwnd, source, ctypes.byref(thumb)):
                continue
            x, y = (copy == "b") * WIDTH // 2, (pair - 1) * HEIGHT // 2
            spectate.dwmapi.DwmUpdateThumbnailProperties(thumb, ctypes.byref(spectate.Properties(
                flags=0x1 | 0x8 | 0x10, dest=wintypes.RECT(x, y, x + WIDTH // 2, y + HEIGHT // 2), visible=True,
                client_only=True)))
            state["thumbs"][pair, copy] = source, thumb
        p, note = state["ffmpeg"], ""
        if locked:
            note = "locked: no picture until someone signs in there"
        if p and (locked or not games or p.poll() is not None):
            if p.poll() is not None and not locked:
                note = "the recording stopped, starting it again"
            p.kill()
            state["ffmpeg"] = None
        elif not p and games and not locked:
            record()
        out.send(b"J", json.dumps({"note": note, "games": {
            f"{pair}{copy}": spectate.test_name(ROOT, pair) for pair, copy in games}}).encode())

    look()
    window.mainloop()


def setup():
    script = (f"$a=New-ScheduledTaskAction -Execute '{Path(sys.executable).with_name('pythonw.exe')}' "
              f"-Argument '{Path(__file__).resolve()} helper' -WorkingDirectory '{HERE}';"
              "$p=New-ScheduledTaskPrincipal -UserId \"$env:COMPUTERNAME\\$env:USERNAME\" -LogonType Interactive "
              "-RunLevel Limited; $s=New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries "
              "-DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Hours 12) -MultipleInstances IgnoreNew;"
              f"Register-ScheduledTask -TaskName {TASK} -Action $a -Principal $p -Settings $s -Force "
              "-Description 'Spectate: streams the test games while a viewer is connected (on demand only)'")
    subprocess.run(["powershell", "-NoProfile", "-Command", script], check=True)


if __name__ == "__main__":
    {"relay": relay, "helper": helper, "setup": setup}[sys.argv[1]]()
