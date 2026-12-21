"""Co-op test runner: two test copies of the game on one PC, compared.

Starts copy A (host) and copy B (friend) made by setup_copies.py, waits until each has moved its saves to its own
test folder, loads the start save in both, waits until B has joined A, runs a scenario, reads the same state from
both games over their lab channels, compares it, and closes only the processes it started. A crash, a hang or a
failed join is a failure. After every run the real My Games\\FalloutNV and AppData\\Local\\FalloutNV are compared
with a backup; any change there is a failure too.

    python -I runner.py --root D:\\nvcoop-test --backup <backup folder> [--scenario idle] [--runs 5]

Exit code 0 when every run passed.
"""

import argparse
import atexit
import ctypes
import hashlib
import json
import math
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from ctypes import wintypes
from pathlib import Path

EARLY_DOCUMENTS = b"for the game from the start"   # in lab builds that use the test Documents from plugin load
SAVE_NAME = "nvtest-start"
LAG_SECONDS = 3.0   # a difference counts only if it lasts this long
POS_TOLERANCE = 200.0   # game units
BODY_HEIGHT_TOLERANCE = 1000.0   # game units: bodies dead in both games (differences())
HEALTH_TOLERANCE = 5.0
DUMP_WAIT = 60.0   # seconds a crashed copy gets to finish its crash dump before it is stopped
DUMP_DONE = r"Crash dump written|Couldn't (write|make) the crash dump"

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
PROCESS_TERMINATE = 0x0001
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
SYNCHRONIZE = 0x00100000


class Failure(Exception):
    pass


# ---------------------------------------------------------------- processes


def process_image(pid):
    h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return None
    try:
        buf = ctypes.create_unicode_buffer(1024)
        size = wintypes.DWORD(len(buf))
        if kernel32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size)):
            return buf.value
        return None
    finally:
        kernel32.CloseHandle(h)


def ini_value(path, key):
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith(key + "="):
            return line.split("=", 1)[1].strip()
    raise SystemExit(f"{key} missing from {path}")


def pair_root(root, pair):
    """Pair 1 is the root itself; pair N (make_pair.py) is root/pairN."""
    return root if pair == 1 else root / f"pair{pair}"


def lock_pair(root):
    """One runner per pair: a lock file holding the runner's process ID. A lock left by a runner that has exited
    is taken over."""
    lock = root / "pair.lock"
    while True:
        try:
            fd = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except FileExistsError:
            try:
                owner = int(lock.read_text().strip() or 0)
            except (OSError, ValueError):
                owner = 0
            if owner and owner != os.getpid() and alive(owner):
                sys.exit(f"{root} is in use by runner process {owner} ({lock}); pick another --pair")
            lock.unlink(missing_ok=True)
            continue
        os.write(fd, str(os.getpid()).encode())
        os.close(fd)
        atexit.register(lambda: lock.unlink(missing_ok=True))
        return


def game_pids_in(folder):
    """FalloutNV.exe processes whose executable is inside this folder."""
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq FalloutNV.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    pids = []
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[1].isdigit():
            image = process_image(int(parts[1]))
            if image and Path(image).resolve().parent == folder.resolve():
                pids.append(int(parts[1]))
    return pids


def alive(pid):
    h = kernel32.OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return False
    try:
        return kernel32.WaitForSingleObject(h, 0) == 0x102   # WAIT_TIMEOUT
    finally:
        kernel32.CloseHandle(h)


def terminate(pid):
    h = kernel32.OpenProcess(PROCESS_TERMINATE, False, pid)
    if h:
        kernel32.TerminateProcess(h, 1)
        kernel32.CloseHandle(h)


# ---------------------------------------------------------------- lab channel


class Lab:
    def __init__(self, pipe):
        self.path = r"\\.\pipe" + "\\" + pipe
        self.f = None

    def connect(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            try:
                self.f = open(self.path, "r+b", buffering=0)
                return
            except OSError:
                time.sleep(0.5)
        raise Failure(f"lab channel {self.path} never opened")

    def ask(self, line):
        if not self.f:
            raise Failure("lab channel not connected")
        try:
            self.f.write((line + "\n").encode("utf-8"))
            data = b""
            while not data.endswith(b"\n"):
                chunk = self.f.read(65536)
                if not chunk:
                    raise Failure(f"lab channel closed while asking {line!r}")
                data += chunk
        except OSError as e:
            raise Failure(f"lab channel error asking {line!r}: {e}")
        return data.decode("utf-8", "replace").strip()

    def close(self):
        if self.f:
            try:
                self.f.close()
            except OSError:
                pass
            self.f = None


# ---------------------------------------------------------------- one game copy


class Copy:
    def __init__(self, root, name, role):
        self.name = name
        self.role = role
        self.folder = root / f"game-{name}"
        self.log = self.folder / "NVCoop.log"
        self.lab = Lab(ini_value(self.folder / "Data" / "NVSE" / "Plugins" / "NVCoop.ini", "LabPipe"))
        self.pid = None
        self.saves = root / f"docs-{name}" / "My Games" / "FalloutNV"

    def start(self):
        for _ in range(120):   # the last run's game can take a while to exit; never stopped from here
            if not game_pids_in(self.folder):
                break
            time.sleep(0.5)
        if game_pids_in(self.folder):
            raise Failure(f"copy {self.name}: a game is already running from {self.folder}")
        dll = self.folder / "Data" / "NVSE" / "Plugins" / "NVCoop.dll"
        if EARLY_DOCUMENTS not in dll.read_bytes():
            # an older lab build uses the real Documents for its first seconds; never start one
            raise SystemExit(f"{dll} moves Documents only after start-up: rebuild it on the current main")
        for stale in self.folder.glob("NVCoop*.log"):
            stale.unlink()
        subprocess.Popen([str(self.folder / "nvse_loader.exe")], cwd=self.folder)
        end = time.time() + 90
        while time.time() < end and not self.pid:
            pids = game_pids_in(self.folder)
            if pids:
                self.pid = pids[0]
            else:
                time.sleep(0.5)
        if not self.pid:
            raise Failure(f"copy {self.name}: FalloutNV.exe never started")

    def log_text(self):
        try:
            return self.log.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def check_alive(self):
        text = self.log_text()
        if "ERROR CRASH:" in text:
            m = re.search(r"ERROR CRASH: (.*)", text)
            raise Failure(f"copy {self.name} ({self.role}) crashed: {m.group(1) if m else ''}")
        if self.pid and not alive(self.pid):
            raise Failure(f"copy {self.name} ({self.role}) closed by itself")

    def wait_log(self, pattern, timeout, what):
        end = time.time() + timeout
        while time.time() < end:
            if re.search(pattern, self.log_text()):
                return
            self.check_alive()
            time.sleep(0.5)
        raise Failure(f"copy {self.name}: timed out waiting for {what}")

    def wait_status(self, pattern, timeout, what):
        end = time.time() + timeout
        last = ""
        while time.time() < end:
            self.check_alive()
            last = self.lab.ask("status")
            if re.search(pattern, last):
                return last
            time.sleep(1)
        raise Failure(f"copy {self.name}: timed out waiting for {what} (last status: {last})")

    def safe_to_load(self):
        """Saves must go to the test folder before anything loads or saves."""
        self.wait_log(r"Test documents: saves now go to .*docs-" + self.name, 120, "the test save folder")
        m = re.search(r"Test documents: saves now go to (.*?) \(was", self.log_text())
        if not m or Path(m.group(1)).resolve() != self.saves.resolve():
            raise Failure(f"copy {self.name}: saves went to {m.group(1) if m else '?'}, not {self.saves}")

    def stop(self):
        self.lab.close()
        if self.pid and alive(self.pid) and "ERROR CRASH:" in self.log_text():
            # the mod writes its crash dump after logging the crash; stopping the game first leaves it empty
            end = time.time() + DUMP_WAIT
            while time.time() < end and alive(self.pid) and not re.search(DUMP_DONE, self.log_text()):
                time.sleep(0.5)
        if self.pid and alive(self.pid):
            terminate(self.pid)   # only the process this run started, by its ID
            for _ in range(120):
                if not alive(self.pid):
                    break
                time.sleep(0.25)


# ---------------------------------------------------------------- state and comparison


def parse_items(reply):
    items = {}
    if reply in ("none", "empty") or not reply:
        return items
    for part in reply.split(" ; "):
        words = part.split(" ", 2)
        if len(words) < 2:
            continue
        kind, key = words[0], words[1]
        fields = {}
        rest = words[2] if len(words) > 2 else ""
        for m in re.finditer(r'(\w+)=("([^"]*)"|\S*)', rest):
            fields[m.group(1)] = m.group(3) if m.group(3) is not None else m.group(2)
        items[f"{kind} {key}"] = fields
    return items


def read_state(copy, quests):
    state = {}
    state.update(parse_items(copy.lab.ask("labstate npcs")))
    rep = copy.lab.ask("labstate rep")
    m = re.match(r"karma (-?\d+)", rep)
    if m:
        state["karma"] = {"value": m.group(1)}
    state.update(parse_items(rep.split(" ; ", 1)[1] if " ; " in rep else ""))
    if quests:
        state.update(parse_items(copy.lab.ask("labstate quests " + " ".join(quests))))
    return state


def in_view(h, me):
    """Whether the host's NPC h is well inside the view of the friend whose own row is me."""
    if h.get("space") != me.get("space"):
        return False
    hp = [float(v) for v in h["pos"].split(",")]
    mp = [float(v) for v in me["pos"].split(",")]
    return math.hypot(hp[0] - mp[0], hp[1] - mp[1]) <= float(me["reach"]) - POS_TOLERANCE


def differences(host, friend):
    """What differs between the two games for things both can see."""
    out = {}
    me = next((v for k, v in friend.items() if k.startswith("me ")), None)
    for key, h in host.items():
        f = friend.get(key)
        if f is None or key.startswith("me "):
            continue   # not near the friend: nothing to compare
        if key.startswith("npc "):
            # an NPC the host runs out of the friend's view isn't in the friend's game, whatever the friend has under
            # its id (its own roll, switched off or back on, or a parked copy): nothing to compare
            if me and not in_view(h, me):
                continue
            if f.get("there") == "0":
                # the friend's copy of it is parked: wrong unless the host's NPC is dead (no copy is made of a dead
                # NPC, npcs.cpp)
                if h.get("dead") == "0":
                    out[f"{key} there"] = ("1", "0")
                continue
            # dead and marked destroyed in both games: a placeholder, such as a levelled list's "nothing spawned"
            # entry, or a body a script got rid of. Both games agree nothing is there; only where the invisible body
            # lies can differ. The game's flag, not form ids, so other mods' placeholders count too
            if all(x.get("dead") == "1" and x.get("destroyed") == "1" for x in (h, f)):
                continue
            # NPCs further from the friend than the mod copies them aren't kept in step (by design)
            if f.get("shown") == "0":
                continue
            # base ids aren't compared: a levelled NPC's base is a temporary form (FF...) made in each game
            for field in ("name", "factions", "dead"):
                if h.get(field) != f.get(field):
                    out[f"{key} {field}"] = (h.get(field), f.get(field))
            if h.get("space") == f.get("space"):
                hp = [float(v) for v in h["pos"].split(",")]
                fp = [float(v) for v in f["pos"].split(",")]
                # where a body comes to rest isn't kept in step yet (ragdolls: upstream PR #10, not taken), so a body
                # counts only when it lies far above or below the other game's: through the ground
                bodies = h.get("dead") == "1" and f.get("dead") == "1"
                apart = abs(hp[2] - fp[2]) > BODY_HEIGHT_TOLERANCE if bodies else \
                    max(abs(a - b) for a, b in zip(hp, fp)) > POS_TOLERANCE
                if apart:
                    out[f"{key} pos"] = (h["pos"], f["pos"])
            if h.get("dead") == "0" and abs(float(h["health"]) - float(f["health"])) > HEALTH_TOLERANCE:
                out[f"{key} health"] = (h["health"], f["health"])
        else:
            if h != f:
                out[key] = (h, f)
    return out


class Watch:
    """Differences that last longer than LAG_SECONDS."""

    def __init__(self, trace=None):
        self.trace = trace
        self.since = {}
        self.lasting = {}
        self.compared = set()
        self.heights = {}   # host's NPCs: [first z seen, lowest z seen]
        self.lows = {}      # host's NPCs: the sample with the lowest z, the one before it and the host's own row
        self.last_seen = {}

    def add(self, diffs, keys, now):
        self.compared |= keys
        for k in list(self.since):
            if k not in diffs:
                del self.since[k]
        for k, v in diffs.items():
            self.since.setdefault(k, now)
            if now - self.since[k] >= LAG_SECONDS:
                self.lasting[k] = v


# ---------------------------------------------------------------- real folders


def tree_hashes(folder):
    out = {}
    for dirpath, _, files in os.walk(folder):
        for f in files:
            p = Path(dirpath) / f
            out[str(p.relative_to(folder))] = hashlib.sha256(p.read_bytes()).hexdigest()
    return out


def real_folders():
    docs = Path(os.path.expandvars(r"%USERPROFILE%"))
    import winreg
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                        r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as k:
        docs = Path(os.path.expandvars(winreg.QueryValueEx(k, "Personal")[0]))
    return {
        "MyGames-FalloutNV": docs / "My Games" / "FalloutNV",
        "LocalAppData-FalloutNV": Path(os.environ["LOCALAPPDATA"]) / "FalloutNV",
    }


def check_real_folders(backup):
    changed = []
    for name, real in real_folders().items():
        a, b = tree_hashes(real), tree_hashes(backup / name)
        for k in sorted(set(a) | set(b)):
            if a.get(k) != b.get(k):
                changed.append(f"{name}\\{k}")
    return changed


def real_snapshot():
    """Every file in the real folders with its time and size, so that a rewrite with the same content counts too."""
    out = {}
    for name, real in real_folders().items():
        for dirpath, _, files in os.walk(real):
            for f in files:
                st = (Path(dirpath) / f).stat()
                out[f"{name}\\{(Path(dirpath) / f).relative_to(real)}"] = (st.st_mtime_ns, st.st_size)
    return out


def real_changes(args):
    """Changed contents against the backup, plus any file written, added or removed since the runner started."""
    changed = check_real_folders(args.backup)
    now = real_snapshot()
    for k in sorted(set(now) | set(args.snapshot)):
        if now.get(k) != args.snapshot.get(k) and k not in changed:
            changed.append(k + " (written)" if k in now and k in args.snapshot else k)
    return changed


# ---------------------------------------------------------------- scenarios


def scenario_idle(host, friend, args, watch):
    """Both stand at the start save; compare for a while."""
    sample(host, friend, args, watch, args.seconds)


def scenario_mismatch(host, friend, args, watch):
    """A deliberate difference the runner must catch: the friend's copy of an NPC gets a faction the host's doesn't."""
    sample(host, friend, args, watch, 4)
    state = parse_items(friend.lab.ask("labstate npcs"))
    npc = next((v for k, v in state.items() if k.startswith("npc ")), None)
    if not npc:
        raise Failure("mismatch scenario: no shared NPC near the friend")
    friend.lab.ask(f"on {npc['local']} addtofaction 0001B2A4 0")   # PlayerFaction: test copies only
    sample(host, friend, args, watch, args.seconds)


# outdoor spots in WastelandNV (cell x, y), far from each other, and interiors to step into and out of
FAR_SPOTS = [(-18, 3), (10, -10), (4, -26), (0, 0), (-6, -14)]
INTERIORS = ["GSDocMitchellHouse", "GSProspectorSaloon", "qasmoke"]


def far_npcs_moving(host, friend, seconds=15):
    """Of the host's NPCs the friend can see while the host is far away, how many moved or changed animation
    in the host's game over a few seconds: the host runs them, so they should not stand frozen."""
    f = parse_items(friend.lab.ask("labstate npcs"))
    refs = [k for k, v in f.items() if k.startswith("npc ") and not k.startswith("npc FF") and v.get("shown") == "1" and v.get("dead") == "0"]
    before = parse_items(host.lab.ask("labstate npcs"))
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)
    after = parse_items(host.lab.ask("labstate npcs"))
    seen = moved = 0
    for k in refs:
        if k not in before or k not in after:
            continue
        seen += 1
        p0 = [float(n) for n in before[k].get("pos", "0,0,0").split(",")]
        p1 = [float(n) for n in after[k].get("pos", "0,0,0").split(",")]
        if max(abs(a - b) for a, b in zip(p0, p1)) > 16 or before[k].get("anim") != after[k].get("anim"):
            moved += 1
    return f"{moved} of {seen}"


def scenario_far(host, friend, args, watch):
    """The friend stands far away outdoors with far areas on; the host goes in and out of buildings and fast
    travels, then the friend leaves while far cells are attached. Catches the far-area crashes."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")   # the spots have enemies: a death means a game over and a reload, a different test
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"farland {args.far_land}"), flush=True)
    print("friend travels:", friend.lab.ask("cow WastelandNV 22 22"), flush=True)
    sample(host, friend, args, watch, 20)
    args.extra["far_npcs_moving"] = [far_npcs_moving(host, friend)]
    end = time.time() + args.seconds
    step = 0
    while time.time() < end:
        if step % 2 == 0:
            x, y = FAR_SPOTS[(step // 2) % len(FAR_SPOTS)]
            print(f"host to {x}, {y}:", host.lab.ask(f"cow WastelandNV {x} {y}"), flush=True)
        else:
            inside = INTERIORS[(step // 2) % len(INTERIORS)]
            print(f"host into {inside}:", host.lab.ask(f"coc {inside}"), flush=True)
        step += 1
        sample(host, friend, args, watch, 12)
    args.extra["far_npcs_moving"].append(far_npcs_moving(host, friend))
    # where the host is when the friend leaves, by run: far away outdoors, indoors, or right next to the friend
    # (the friend's far cells become the host's own grid cells)
    ending = ("outdoors far", "indoors", "next to the friend")[(args.run_number - 1) % 3]
    print("friend leaves with the host", ending, flush=True)
    host.lab.ask(f"cow WastelandNV {FAR_SPOTS[0][0]} {FAR_SPOTS[0][1]}")
    sample(host, friend, args, watch, 15)
    if ending == "indoors":
        host.lab.ask(f"coc {INTERIORS[0]}")
        sample(host, friend, args, watch, 10)
    elif ending == "next to the friend":
        host.lab.ask("cow WastelandNV 21 21")
        sample(host, friend, args, watch, 4)
    # the friend leaves while the host has far cells attached around them
    friend.stop()
    end = time.time() + 20
    while time.time() < end:
        host.check_alive()
        time.sleep(0.5)
    watch.compared.add("far")   # this scenario passes on no crash; the comparison above still counts
    land = args.extra["far_land"] = far_land(host.log_text())
    fell = args.extra["fell_through"] = fell_through(watch)
    if fell:
        args.extra["fell_where"] = fell_where(watch)
    if fell:
        raise Failure(f"{len(fell)} NPCs fell through the ground in the host's game: {fell}")
    if args.far_land == "on" and land["not_ready_after_loading"]:
        raise Failure(f"far cells' land not ready after loading it: {land}")


# where the host goes indoors in the fargrid scenario (cell x, y); the friend stands FARGRID_GAP cells east of it
FARGRID_SPOTS = [(-18, 3), (0, 0), (-6, -14), (10, -10)]
FARGRID_GAP = 2
FARGRID_ENDINGS = ("friend goes indoors", "host comes out", "friend quits")
# the host's interior, and where the friend goes in (the host's interior, as in one of the crashes seen in play, or another);
# the Prospector Saloon starts a conversation, and far cells wait while a menu is up
FARGRID_HOST_INSIDE = "GSDocMitchellHouse"
FARGRID_FRIEND_INSIDE = ["GSDocMitchellHouse", "qasmoke"]


def scenario_fargrid(host, friend, args, watch):
    """The far-area crash as the players' logs show it (+25893A, 2026-12-18): the friend stands just outside the host's
    grid; the host goes indoors, so the host's far cells around the friend take in cells of the host's own grid
    (the game keeps it while indoors). Then, by cycle: the friend goes indoors too (all far cells let go while the
    host is indoors), the host comes out next to the friend (the far cells become grid cells), or the friend quits
    (all let go at once). The host comes back out after each. Repeats until --seconds run out; the friend quits
    only in the last cycle."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"farland {args.far_land}"), flush=True)
    end = time.time() + args.seconds
    cycle = (args.run_number - 1) * 2   # each run starts at another spot and ending
    while True:
        hx, hy = FARGRID_SPOTS[cycle % len(FARGRID_SPOTS)]
        last = time.time() >= end
        ending = FARGRID_ENDINGS[2] if last else FARGRID_ENDINGS[cycle % 2]
        print(f"cycle {cycle}: host at {hx}, {hy}, friend at {hx + FARGRID_GAP}, {hy}; {ending}", flush=True)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        friend.lab.ask(f"cow WastelandNV {hx + FARGRID_GAP} {hy}")
        sample(host, friend, args, watch, 12)
        host.lab.ask(f"coc {FARGRID_HOST_INSIDE}")
        sample(host, friend, args, watch, 16)   # 25 far cells, one every 0.5 s
        if ending == "friend goes indoors":
            friend.lab.ask(f"coc {FARGRID_FRIEND_INSIDE[(cycle // 2) % 2]}")
            sample(host, friend, args, watch, 15)
            host.lab.ask(f"cow WastelandNV {hx} {hy}")
            sample(host, friend, args, watch, 15)
        elif ending == "host comes out":
            # where it went in (the game re-attaches its grid as it left it) or a cell on (the grid is loaded again)
            host.lab.ask(f"cow WastelandNV {hx + (cycle // 2) % 2} {hy}")
            sample(host, friend, args, watch, 15)
        else:
            friend.stop()
            for _ in range(2):
                wait_host(host, 15)
                host.lab.ask(f"cow WastelandNV {hx} {hy}")
            wait_host(host, 10)
            break
        cycle += 1
    watch.compared.add("fargrid")


def soak_save_load(host, friend, args, watch, name):
    print("host saves:", host.lab.ask(f'save "{name}"'), flush=True)
    time.sleep(5)
    print("host loads:", host.lab.ask(f'load "{name}"'), flush=True)
    time.sleep(5)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")


def scenario_followload(host, friend, args, watch):
    """The soak's friend crash at +159456 (2026-12-20): the friend stands two cells from the host, which saves and
    loads; the friend loads its linked save and then follows the host. Repeats until --seconds run out."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    end = time.time() + args.seconds
    cycle = args.run_number - 1
    loads = 0
    while time.time() < end:
        hx, hy = FAR_SPOTS[cycle % len(FAR_SPOTS)]
        print(f"cycle {cycle}: host at {hx}, {hy}, friend two cells off; the host saves and loads", flush=True)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        friend.lab.ask(f"cow WastelandNV {hx} {hy}")
        sample(host, friend, args, watch, 10)
        friend.lab.ask(f"cow WastelandNV {hx + FARGRID_GAP} {hy}")
        sample(host, friend, args, watch, 8)
        soak_save_load(host, friend, args, watch, "nvtest-follow")
        loads += 1
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        sample(host, friend, args, watch, 15)
        cycle += 1
    args.extra["loads"] = loads
    watch.compared.add("followload")


def scenario_soak(host, friend, args, watch):
    """A long session with far areas on, chaining what a real one does until --seconds run out: both travel to a
    spot together; the friend moves two cells off and the host goes in and out of a building; then, by cycle, the
    host saves and loads (the friend follows), the friend quits and joins again (and travels back to the host), or
    the host travels far away and back. Passes on no crash and no NPC through the ground; differences are kept."""
    def setup():
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        host.lab.ask("farareas on")
        host.lab.ask(f"farland {args.far_land}")

    setup()
    end = time.time() + args.seconds
    cycle = args.run_number - 1   # each run starts at another spot and step
    done = {"save_load": 0, "rejoin": 0, "far_travel": 0, "cycles": 0}
    while time.time() < end:
        hx, hy = FAR_SPOTS[cycle % len(FAR_SPOTS)]
        print(f"cycle {cycle}: both to {hx}, {hy}", flush=True)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        friend.lab.ask(f"cow WastelandNV {hx} {hy}")
        sample(host, friend, args, watch, 12)
        friend.lab.ask(f"cow WastelandNV {hx + FARGRID_GAP} {hy}")
        sample(host, friend, args, watch, 8)
        inside = INTERIORS[cycle % len(INTERIORS)]
        print(f"  host into {inside} with the friend two cells off", flush=True)
        host.lab.ask(f"coc {inside}")
        sample(host, friend, args, watch, 16)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        sample(host, friend, args, watch, 12)
        step = cycle % 3
        if step == 0:
            soak_save_load(host, friend, args, watch, "nvtest-soak")
            setup()
            done["save_load"] += 1
        elif step == 1:
            print("  friend quits and joins again", flush=True)
            rejoin(host, friend, args)
            setup()
            friend.lab.ask(f"cow WastelandNV {hx} {hy}")
            done["rejoin"] += 1
        else:
            fx, fy = FAR_SPOTS[(cycle + 2) % len(FAR_SPOTS)]
            print(f"  host travels far away to {fx}, {fy} and back", flush=True)
            host.lab.ask(f"cow WastelandNV {fx} {fy}")
            sample(host, friend, args, watch, 15)
            host.lab.ask(f"cow WastelandNV {hx} {hy}")
            done["far_travel"] += 1
        sample(host, friend, args, watch, 12)
        cycle += 1
        done["cycles"] += 1
    args.extra["soak"] = done
    watch.compared.add("soak")
    fell = args.extra["fell_through"] = fell_through(watch)
    if fell:
        args.extra["fell_where"] = fell_where(watch)
        raise Failure(f"{len(fell)} NPCs fell through the ground in the host's game: {fell}")


def wait_host(host, seconds):
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        time.sleep(0.5)


# levelled NPCs the friend must copy (Primm's bandit bases, brief part 4), and where to spawn them
LEVELLED_BASES = ["001689C1", "001689C2"]
LEVELLED_PLACES = [None, (-18, 3), (10, -10)]   # None: where the save starts (Primm)


def scenario_levelled(host, friend, args, watch):
    """The host spawns levelled NPCs next to both players, so the friend has to make copies; name, factions and
    death must match. Then the friend kills one and reputation must change the same in both games."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for place in LEVELLED_PLACES:
        if place:
            for c in (host, friend):
                c.lab.ask(f"cow WastelandNV {place[0]} {place[1]}")
            sample(host, friend, args, watch, 15)
        for base in LEVELLED_BASES:
            print(f"host spawns {base} at {place or 'start'}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
        sample(host, friend, args, watch, args.seconds / len(LEVELLED_PLACES))
        f = parse_items(friend.lab.ask("labstate npcs"))
        made = [v for k, v in f.items() if k.startswith("npc FF") and v.get("dead") == "0" and v.get("shown") == "1"]
        print(f"friend sees {len(made)} spawned NPCs:", "; ".join(
            f'{v.get("name")} base={v.get("base")} factions={v.get("factions")}' for v in made), flush=True)
        if made and args.kill_by == "friend":
            print("friend kills one:", friend.lab.ask(f"killhere {made[0]['local']}"), flush=True)
            sample(host, friend, args, watch, 10)
        elif made:
            key = next(k for k, v in f.items() if v is made[0]).split(" ", 1)[1]
            print("host kills one:", host.lab.ask(f"on {key} kill player"), flush=True)
            sample(host, friend, args, watch, 10)
    # the same after the host saves and loads (the friend follows), and after the friend leaves and joins again
    print("host saves:", host.lab.ask('save "nvtest-levelled"'), flush=True)
    time.sleep(5)
    print("host loads:", host.lab.ask('load "nvtest-levelled"'), flush=True)
    time.sleep(5)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 20)
    friend.stop()
    friend.pid = None
    shutil.copy2(friend.log, args.out_dir / "b-NVCoop-before-rejoin.log")
    friend.start()
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    friend.lab.ask(f'load "{SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    host.wait_status(r"\(1 others\)", 60, "the host seeing the friend again")
    print("friend joined again", flush=True)
    sample(host, friend, args, watch, 20)
    watch.compared.add("levelled")


# how long a copy killed in the friend's game alone may stay dead: the first try waits 2 s, then 3 tries 3 s apart,
# then it is switched off and a copy of the host's is made (npcs.cpp, copy_revive.h)
DEAD_HERE_SECONDS = 30
DEAD_HERE_MADE = 3   # made copies killed per run
REVIVE_LINES = re.compile(r"NPCs: .*(bringing it back|making a new copy|stays dead here).*")


def kill_here_and_wait(host, friend, key, local, kind):
    """Kills the friend's copy of the host's NPC `key` in the friend's game alone; it must be alive again there
    within DEAD_HERE_SECONDS while the host's stays alive, and neither game may crash."""
    # the player as killer, as in the levelled runs that crashed (kNVSE reacts to the kill); the host isn't told.
    # killhere: the friend's own scripts no longer kill an NPC the host runs (scenario_scriptkill)
    print(f"friend kills its {kind} copy {local} of {key} here alone:", friend.lab.ask(f"killhere {local}"),
          flush=True)
    end = time.time() + DEAD_HERE_SECONDS
    while True:
        host.check_alive()
        friend.check_alive()
        h = parse_items(host.lab.ask("labstate npcs")).get(f"npc {key}")
        f = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}")
        if h and h.get("dead") != "0":
            raise Failure(f"dead here scenario: the host's {key} died too; the kill wasn't the friend's alone")
        if f and f.get("dead") == "0":
            print(f"friend's copy of {key} is alive again (now {f.get('local')})", flush=True)
            return
        if time.time() > end:
            raise Failure(f"dead here scenario: the friend's {kind} copy of {key} still dead after "
                          f"{DEAD_HERE_SECONDS} s" + ("" if f else " (or gone)"))
        time.sleep(0.5)


def scenario_deadhere(host, friend, args, watch):
    """A copy dies in the friend's game alone (the friend's revive crash): one of an NPC both games have, which is
    brought back, then DEAD_HERE_MADE the friend made of levelled NPCs the host spawned, which are made again. The friend must
    not crash and both must match afterwards."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 10)

    def living(kind):
        f = parse_items(friend.lab.ask("labstate npcs"))
        for k, v in f.items():
            key = k.split(" ", 1)[1]
            own = v.get("local") == key
            if k.startswith("npc ") and v.get("dead") == "0" and v.get("shown") == "1" and own == (kind == "own"):
                return key, v["local"]
        return None

    own = living("own")
    if not own:
        raise Failure("dead here scenario: no living copy of an NPC both games have near the friend")
    kill_here_and_wait(host, friend, *own, "own")
    sample(host, friend, args, watch, 10)

    # reviving a made copy crashed the friend in about half the levelled runs: several per run
    for i in range(DEAD_HERE_MADE):
        base = LEVELLED_BASES[i % len(LEVELLED_BASES)]
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
        sample(host, friend, args, watch, 15)
        made = living("made")
        if not made:
            raise Failure("dead here scenario: the friend made no copy of the spawned NPC")
        kill_here_and_wait(host, friend, *made, "made")
        sample(host, friend, args, watch, 10)
    sample(host, friend, args, watch, args.seconds)
    for line in REVIVE_LINES.finditer(friend.log_text()):
        print("friend:", line.group(0), flush=True)
    watch.compared.add("deadhere")


FIGHT_REVIVES = 3   # NPCs both games have, killed in the friend's game alone during a fight


def scenario_fightrevive(host, friend, args, watch):
    """The revive crash in combat (kNVSE.dll+9BDF1): convicts the host spawns at Primm fight the NCR troopers; the
    friend kills, in its game alone, NPCs both games have, one at a time. Each is brought back and must survive the
    fight going on: its next blends (getting up, drawing its weapon) broke kNVSE after ResurrectActor 1."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for base in LEVELLED_BASES:
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
    sample(host, friend, args, watch, 20)
    killed = set()
    for _ in range(FIGHT_REVIVES):
        f = parse_items(friend.lab.ask("labstate npcs"))
        own = [(k.split(" ", 1)[1], v) for k, v in f.items() if k.startswith("npc ") and v.get("dead") == "0"
               and v.get("shown") == "1" and v.get("local") == k.split(" ", 1)[1]]
        own = [(key, v) for key, v in own if key not in killed and not key.startswith("FF")]
        if not own:
            break
        # the NCR troopers first: they are the ones the crashed runs brought back
        own.sort(key=lambda kv: "NCR" not in kv[1].get("name", ""))
        key, v = own[0]
        killed.add(key)
        print(f"reviving {v.get('name')}:", flush=True)
        kill_here_and_wait(host, friend, key, v["local"], "own")
        sample(host, friend, args, watch, 20)
    if not killed:
        raise Failure("fight revive scenario: no living NPC both games have near the friend")
    for line in REVIVE_LINES.finditer(friend.log_text()):
        print("friend:", line.group(0), flush=True)
    watch.compared.add("fightrevive")


def party(copy):
    """XP, karma and kill counts as the game shows them (labstate rep)."""
    state = read_state(copy, [])
    me = state.get("progress me", {})
    return {"xp": int(me.get("xp", -1)), "karma": int(state.get("karma", {}).get("value", 0)),
            "people": int(me.get("people", -1)), "creatures": int(me.get("creatures", -1))}


def reputations(copy):
    return {k: v for k, v in read_state(copy, []).items() if k.startswith("rep ")}


def living_shared(friend):
    """NPCs both games have, alive and shown near the friend: (the host's ref, the friend's copy)."""
    f = parse_items(friend.lab.ask("labstate npcs"))
    return [(k.split(" ", 1)[1], v) for k, v in f.items() if k.startswith("npc ") and v.get("dead") == "0"
            and v.get("shown") == "1" and v.get("there") != "0"]


def scenario_progress(host, friend, args, watch):
    """The host's game decides XP, karma, kill counts and reputation, and the friend's shows them. The friend kills
    an NPC both games have (the host's game must pay it), then kills its copy of one in its game alone (nobody is
    paid), the host kills one, both games change a reputation by console, and the friend leaves and joins again
    from its own older save. XP, karma, kill counts and reputations must match throughout."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for base in LEVELLED_BASES:
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
    sample(host, friend, args, watch, 15)
    start = party(host)
    print("party at the start:", start, "friend:", party(friend), flush=True)
    if start["xp"] < 0 or start["people"] < 0:
        raise Failure("progress scenario: the game can't tell XP or kill counts (labstate rep)")

    shared = living_shared(friend)
    if len(shared) < 2:
        raise Failure("progress scenario: fewer than two living NPCs both games have near the friend")
    key, v = shared[0]
    print(f"friend kills {v.get('name')} {key} with a shot the host hears of:", friend.lab.ask(f"labkill {key}"),
          flush=True)
    sample(host, friend, args, watch, 10)
    after_shared = party(host)
    print("party after the friend's kill:", after_shared, flush=True)
    h = parse_items(host.lab.ask("labstate npcs")).get(f"npc {key}", {})
    if h.get("dead") != "1":
        raise Failure(f"progress scenario: the friend's kill of {key} didn't kill the host's NPC")
    if after_shared["xp"] <= start["xp"] or after_shared["people"] + after_shared["creatures"] <= \
            start["people"] + start["creatures"]:
        raise Failure(f"progress scenario: the host's game didn't pay the friend's kill ({start} -> {after_shared})")
    args.extra["paid_for_the_friends_kill"] = {k: after_shared[k] - start[k] for k in start}

    touched = {key}
    key, v = next((kv for kv in living_shared(friend) if kv[0] not in touched), (None, None))
    if not key:
        raise Failure("progress scenario: no second living NPC both games have near the friend")
    print(f"friend kills its copy {v['local']} of {key} in its game alone:",
          friend.lab.ask(f"killhere {v['local']}"), flush=True)
    touched.add(key)
    sample(host, friend, args, watch, 10)
    after_alone = party(host)
    print("party after the friend's kill in its game alone:", after_alone, flush=True)
    if after_alone != after_shared:
        raise Failure(f"progress scenario: a kill in the friend's game alone changed the host's ({after_shared} -> "
                      f"{after_alone})")

    h = parse_items(host.lab.ask("labstate npcs"))
    mine = [k.split(" ", 1)[1] for k, x in h.items() if k.startswith("npc ") and x.get("dead") == "0"
            and k.split(" ", 1)[1] in {s[0] for s in living_shared(friend)} - touched]
    if mine:
        print(f"host kills {mine[0]}:", host.lab.ask(f"on {mine[0]} kill player"), flush=True)
        sample(host, friend, args, watch, 10)
        print("party after the host's kill:", party(host), flush=True)

    reps = sorted(reputations(host))
    if reps:
        form = reps[0].split(" ", 1)[1]
        before = reputations(host)
        print(f"friend changes reputation {form} by console:", friend.lab.ask(f"addreputation {form} 1 5"), flush=True)
        sample(host, friend, args, watch, 8)
        if reputations(host) != before:
            raise Failure(f"progress scenario: the friend's own reputation change reached the host's game")
        print(f"host changes reputation {form} by console:", host.lab.ask(f"addreputation {form} 0 5"), flush=True)
        sample(host, friend, args, watch, 8)
        print("reputation now:", reputations(host).get(f"rep {form}"), reputations(friend).get(f"rep {form}"),
              flush=True)

    # the friend leaves and joins again from the start save, which has its own older XP, karma and kills
    friend.stop()
    friend.pid = None
    shutil.copy2(friend.log, args.out_dir / "b-NVCoop-before-rejoin.log")
    friend.start()
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    friend.lab.ask(f'load "{SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    host.wait_status(r"\(1 others\)", 60, "the host seeing the friend again")
    print("friend joined again", flush=True)
    sample(host, friend, args, watch, 20)
    print("party at the end:", party(host), "friend:", party(friend), flush=True)
    watch.compared.add("progress")

GAME_OVER = re.compile(r"Game over: .*|.* Game over!.*")


def no_game_over(host, friend, what):
    for c in (host, friend):
        m = GAME_OVER.search(c.log_text())
        if m:
            raise Failure(f"script kill scenario: {what} ended the session ({c.role}: {m.group(0)})")


def shared_living(friend, skip=()):
    """The friend's view of NPCs both games have, alive and shown: [(host id, friend's id)]."""
    f = parse_items(friend.lab.ask("labstate npcs"))
    return [(k.split(" ", 1)[1], v["local"]) for k, v in f.items() if k.startswith("npc ") and v.get("dead") == "0"
            and v.get("shown") == "1" and v.get("there") != "0" and k.split(" ", 1)[1] not in skip
            and not k.split(" ", 1)[1].startswith("FF")]


def dead_in(copy, key):
    v = parse_items(copy.lab.ask("labstate npcs")).get(f"npc {key}")
    return v is not None and v.get("dead") != "0"


def scenario_scriptkill(host, friend, args, watch):
    """Scripts (console lines, which the game runs as scripts) kill NPCs and players in each game. The host's game
    decides and the friend's shows it: a script kill of an NPC in the host's game shows in the friend's; one in the
    friend's game is not done there (the host's game runs the same object scripts); a script kill of either player
    ends the session for both (the friend's in odd runs, the host's in even ones)."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 10)

    # 1. a script in the host's game kills an NPC both games have: dead in both, the session goes on
    living = shared_living(friend)
    if len(living) < 2:
        raise Failure("script kill scenario: fewer than two living NPCs both games have near the friend")
    key, _ = living[0]
    print(f"host's script kills {key}:", host.lab.ask(f"on {key} kill"), flush=True)
    end = time.time() + 10
    while not dead_in(friend, key):
        if time.time() > end:
            raise Failure(f"script kill scenario: {key}, killed by the host's script, still alive in the friend's game")
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)
    print(f"{key} dead in the friend's game too", flush=True)
    sample(host, friend, args, watch, 10)
    no_game_over(host, friend, "the host's script killing an NPC")

    # 2. a script in the friend's game kills an NPC both games have: the host's game decides, so it lives in both
    key, local = shared_living(friend, skip={key})[0]
    print(f"friend's script kills its copy {local} of {key}:", friend.lab.ask(f"on {local} kill"), flush=True)
    end = time.time() + 10
    while time.time() < end:
        if dead_in(friend, key):
            raise Failure(f"script kill scenario: the friend's script killed {key} in the friend's game alone")
        if dead_in(host, key):
            raise Failure(f"script kill scenario: the friend's script killed the host's {key}")
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)
    sample(host, friend, args, watch, 5)
    no_game_over(host, friend, "the friend's script killing an NPC")

    # 3. a scripted death ends the game for both, whichever player it is (decided 2026-12-20): the friend's in odd runs,
    # the host's in even ones; the host's game sends the game over and the friend's shows it
    for c in (host, friend):
        c.lab.ask("tgm")   # off again: god mode would keep the player alive
    dying = friend if args.run_number % 2 else host
    print(f"{dying.role}'s script kills the {dying.role}'s player:", dying.lab.ask("player.kill"), flush=True)
    host.wait_log(r"Game over: .* was killed", 15, f"the host's game over for the {dying.role}'s death")
    friend.wait_log(r"was killed\. Game over!", 15, "the friend showing the game over")
    print(f"the {dying.role}'s scripted death ended the session for both", flush=True)
    for c in (host, friend):
        c.check_alive()
    watch.compared.add("scriptkill")


def crash_log_faults(text):
    """What a crash log says about the crash reporter itself (crash.cpp): whether it got to the end, and the faults
    of its own the lab's error tracing caught after the crash (second_copy.cpp traces the first 30 of a game's)."""
    after = text.split("ERROR CRASH:", 1)[1] if "ERROR CRASH:" in text else ""
    return {"crash": bool(after), "finished": bool(re.search(r"ERROR Menus open:", after)),
            "dump": bool(re.search(DUMP_DONE, after)),
            "own_faults": len(re.findall(r"Error C0000005 +in NVCoop\.dll", after))}


def scenario_crashlog(host, friend, args, watch):
    """The friend's game crashes on purpose once the games have met (lab line crashtest, on the game's thread). The
    crash log must reach its end and the crash reporter must fault nowhere itself."""
    sample(host, friend, args, watch, 10)
    try:
        friend.lab.ask("crashtest")
    except Failure:
        pass   # the game died while answering
    end = time.time() + DUMP_WAIT
    while time.time() < end and not re.search(DUMP_DONE, friend.log_text()):
        time.sleep(0.5)
    texts = [p.read_text(encoding="utf-8", errors="replace") for p in friend.folder.glob("NVCoop-crash-*.log")]
    found = crash_log_faults(texts[-1] if texts else friend.log_text())
    args.extra["crash_log"] = found
    if not found["crash"] or not found["finished"] or not found["dump"]:
        raise Failure(f"the friend's crash log is incomplete: {found}")
    if found["own_faults"]:
        raise Failure(f"the crash reporter faulted {found['own_faults']} times while writing the log")
    host.check_alive()


def rejoin(host, friend, args):
    """The friend leaves and joins again from the start save."""
    friend.stop()
    friend.pid = None
    shutil.copy2(friend.log, args.out_dir / "b-NVCoop-before-rejoin.log")
    friend.start()
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    friend.lab.ask(f'load "{SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    host.wait_status(r"\(1 others\)", 60, "the host seeing the friend again")
    print("friend joined again", flush=True)


COPY_HEALTH_TOP = 80   # the most health the host gives its spawned NPCs (a new convict starts with 10)
COPY_HEALTH_LEFT = 0.8   # share of it the host leaves them, above what a new copy starts with


def scenario_copyhealth(host, friend, args, watch):
    """A copy's health after a rejoin: the host spawns convicts, gives them more health than a new copy starts with
    and hurts them, without killing, so that their health then stays put; the friend leaves and joins again and
    makes new copies of them. Each copy's health must match the host's within the lag allowed (in two runs of
    2026-12-20 one stayed off for 7 and 42 s)."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for base in LEVELLED_BASES:
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
    sample(host, friend, args, watch, 15)
    hurt = 0
    hurt_keys = []
    h = parse_items(host.lab.ask("labstate npcs"))
    for key, _ in living_shared(friend):
        v = h.get(f"npc {key}", {})
        if not key.startswith("FF") or v.get("dead") != "0":
            continue
        health = float(v.get("health", "0"))
        if health >= 4:
            # as in the lag seen: the host's NPC has more health than a new copy starts with (a levelled roll that
            # went up with the host's level), and less than its most
            top = COPY_HEALTH_TOP + 4 * hurt
            left = round(top * COPY_HEALTH_LEFT) - hurt
            print(f"host gives {v.get('name')} {key} {top} health and hurts it to {left}:",
                  host.lab.ask(f"on {key} setav health {top}"),
                  host.lab.ask(f"on {key} damageav health {top - left}"), flush=True)
            hurt += 1
            hurt_keys.append(key)
    if not hurt:
        print("host's NPCs:", {k: (v.get("name"), v.get("health"), v.get("dead")) for k, v in h.items()}, flush=True)
        print("friend's living shared:", [k for k, _ in living_shared(friend)], flush=True)
        raise Failure("copy health scenario: no living NPC the host spawned to hurt")
    sample(host, friend, args, watch, 10)
    rejoin(host, friend, args)
    sample(host, friend, args, watch, 30)
    # the comparisons allow HEALTH_TOLERANCE, which hides a copy left a few points off for good: here, with the
    # NPCs' health long settled, each copy must show the host's exactly
    h, f = parse_items(host.lab.ask("labstate npcs")), parse_items(friend.lab.ask("labstate npcs"))
    off = {key: (h.get(f"npc {key}", {}).get("health"), f.get(f"npc {key}", {}).get("health")) for key in hurt_keys
           if f.get(f"npc {key}", {}).get("dead") == "0" and h.get(f"npc {key}", {}).get("dead") == "0"}
    off = {key: v for key, v in off.items() if v[0] != v[1]}
    args.extra["health_off_at_end"] = off
    drifts = re.findall(r"NPCs: .* went to health .*set again", friend.log_text())
    for line in drifts:
        print("friend:", line, flush=True)
    args.extra["health_set_again"] = len(drifts)
    if off:
        raise Failure(f"copy health scenario: 30 s after the rejoin, copies' health differs from the host's "
                      f"(host, friend): {off}")
    watch.compared.add("copyhealth")
def locks_of(copy):
    return {k.split(" ", 1)[1]: v for k, v in parse_items(copy.lab.ask("labstate locks")).items()
            if k.startswith("lock ")}


def lock_view(v):
    return (v.get("locked"), v.get("open")) if v else None


def wait_lock(host, friend, ref, want, seconds, what):
    """Wait until both games show the lock ref as want (locked, open) and stay so for 2 s; fail if not."""
    end, since, h, f = time.time() + seconds, None, None, None
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h, f = lock_view(locks_of(host).get(ref)), lock_view(locks_of(friend).get(ref))
        if h == f and h and (h[0] == want[0] or (want[0] == "locked" and h[0] != "0")) and want[1] in (None, h[1]):
            since = since or time.time()
            if time.time() - since >= 2:
                print(f"  {ref} {what}: both games show locked={h[0]} open={h[1]}", flush=True)
                return
        else:
            since = None
        time.sleep(0.5)
    dist = locks_of(friend).get(ref, {}).get("dist")
    raise Failure(f"locks scenario: {ref} {what}: host shows {h}, friend {f}, wanted {want} in both "
                  f"(locked, open); the friend is {dist} from it")


def wait_party_match(host, friend, seconds, what):
    end = time.time() + seconds
    while time.time() < end:
        h, f = party(host), party(friend)
        if h["xp"] == f["xp"] and h["karma"] == f["karma"]:
            return h
        time.sleep(0.5)
    raise Failure(f"locks scenario: XP or karma differ after {what}: host {party(host)}, friend {party(friend)}")


def wait_quiet(host, friend, seconds):
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)


def go_to(copy, ref, host, friend):
    print(f"  {copy.role} goes to {ref}:", copy.lab.ask(f"player.moveto {ref}"), flush=True)
    wait_quiet(host, friend, 4)
    print(f"  {copy.role} is {locks_of(copy).get(ref, {}).get('dist')} from it", flush=True)


def quest_stage(copy, quest):
    v = parse_items(copy.lab.ask(f"labstate quests {quest}")).get(f"quest {quest}", {})
    return int(v.get("stage", -99))


def wait_stage(host, friend, quest, want, seconds, what):
    end = time.time() + seconds
    while time.time() < end:
        h, f = quest_stage(host, quest), quest_stage(friend, quest)
        if h == f == want:
            print(f"  quest {quest} {what}: stage {want} in both games", flush=True)
            return
        time.sleep(0.5)
    raise Failure(f"locks scenario: quest {quest} {what}: host stage {quest_stage(host, quest)}, friend "
                  f"{quest_stage(friend, quest)}, wanted {want} in both")


SUITE = "Lucky38SuiteFloor22"   # doors that stay in the cell and a terminal, nobody hostile


OWNER_NPC = "VFSSilverRushWarehouseNCRTrooper"   # an NCR trooper: in NCRFactionNV
OWNER_FACTION = "NCRFactionNV"


def owned_line(host, ref, since):
    """The host's line for an owned lock the friend opened, after log offset since: (karma, seen, attack)."""
    m = None
    for m in re.finditer(rf"Locks: {ref} is owned by \w+ \((?:not )?evil\): (-?\d+) karma; (no one|\d+ of theirs saw)"
                         rf"[^\r\n]*", host.log_text()[since:]):
        pass
    return (int(m.group(1)), m.group(2) != "no one", "they attack" in m.group(0)) if m else None


def face_friend(host, witness, standin):
    """Turn the host's NPC witness to face the friend's character standin, from where both are in the host's game."""
    print(f"  the witness {witness} turns to the friend's character:", host.lab.ask(f"labface {witness} {standin}"),
          flush=True)


def owned_pick(host, friend, door, what, witness=None):
    """The friend picks door, which the host's game locked; the host's line and the karma both games show. A witness
    (the host's ref) is turned to face the friend's character first."""
    go_to(friend, door, host, friend)
    if witness:
        standin = next((v["ref"] for k, v in parse_items(host.lab.ask("labstate standins")).items()
                        if k.startswith("standin ")), None)
        if standin:
            # a placed trooper walks off on its own package: back to the door first
            print(f"  the witness {witness} comes back to {door}:", host.lab.ask(f"on {witness} moveto {door}"),
                  flush=True)
            # look turns only its head: turn its body to face where the friend stands, as a guard watching would.
            # Once the two have settled apart (moved onto the same door, they start in one spot), and again after
            print(f"  the witness {witness} looks at the friend's character {standin}:",
                  host.lab.ask(f"on {witness} look {standin}"), flush=True)
            for _ in range(2):
                time.sleep(1.5)
                face_friend(host, witness, standin)
            print("  its heading to it:", host.lab.ask(f"on {witness} getheadingangle {standin}"), "distance:",
                  host.lab.ask(f"on {witness} getdistance {standin}"), flush=True)
    before = wait_party_match(host, friend, 10, f"before {what}")
    since = len(host.log_text())
    print(f"friend picks {door} ({what})", friend.lab.ask(f"labpick {door}"), flush=True)
    wait_lock(host, friend, door, ("0", None), 12, f"picked by the friend ({what})")
    end, line = time.time() + 10, None
    while time.time() < end and not line:
        line = owned_line(host, door, since)
        time.sleep(0.5)
    if not line:
        raise Failure(f"locks scenario: no owned-lock line in the host's log for {what}")
    wait_quiet(host, friend, 2)
    after = wait_party_match(host, friend, 10, what)
    print(f"  {what}: host says {line[0]} karma, seen={line[1]}, attack={line[2]}; party karma {before['karma']} -> "
          f"{after['karma']}", flush=True)
    return line, before, after


def owned_locks(host, friend, args, d2, d3):
    """An owned door picked by the friend, unseen (karma only) and seen by the owner's people (karma, a crime; caught
    again the same day, they attack the friend's character)."""
    out = args.extra.setdefault("owned", {})
    # unseen, owned by an NPC who isn't here: karma as the game's table says, no crime
    print("host makes", d3, "owned by", OWNER_NPC, host.lab.ask(f"on {d3} setownership {OWNER_NPC}"), "and locks it",
          host.lab.ask(f"on {d3} lock 25"), flush=True)
    wait_lock(host, friend, d3, ("1", None), 10, "owned and locked by the host")
    line, before, after = owned_pick(host, friend, d3, "an owned lock, unseen")
    if line[1] or line[2]:
        raise Failure(f"locks scenario: an unseen owned pick was taken as seen ({line})")
    if after["karma"] - before["karma"] != line[0] or line[0] > 0:
        raise Failure(f"locks scenario: karma for an unseen owned pick: host's line says {line[0]}, party went "
                      f"{before['karma']} -> {after['karma']}")
    out["unseen_karma"] = line[0]

    # seen: d2 owned by the NCR, with a trooper standing at it, who sees the friend pick it
    go_to(host, d2, host, friend)
    if locks_of(host).get(d2, {}).get("open") == "1":
        print("host closes", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
        wait_lock(host, friend, d2, ("0", "0"), 10, "closed by the host")
    npcs_before = {k for k in parse_items(host.lab.ask("labstate npcs")) if k.startswith("npc ")}
    print("host places a trooper at", d2, host.lab.ask(f"on {d2} placeatme {OWNER_NPC} 1"), flush=True)
    print("host makes", d2, "owned by", OWNER_FACTION, host.lab.ask(f"on {d2} setownership {OWNER_FACTION}"),
          "and locks it", host.lab.ask(f"on {d2} lock 25"), flush=True)
    wait_lock(host, friend, d2, ("1", "0"), 10, "owned and locked by the host")
    time.sleep(4)   # the trooper's detection catches up
    witness = sorted({k for k in parse_items(host.lab.ask("labstate npcs")) if k.startswith("npc ")} - npcs_before)
    print("  the trooper:", witness, flush=True)
    trooper = witness[0].split(" ", 1)[1] if witness else None
    line, before, after = owned_pick(host, friend, d2, "an owned lock, seen", trooper)
    if not line[1] or line[2]:
        raise Failure(f"locks scenario: the trooper at {d2} didn't see the friend's pick, or attacked at once ({line})")
    if after["karma"] - before["karma"] != line[0] or line[0] >= 0:
        raise Failure(f"locks scenario: karma for a seen owned pick: host's line says {line[0]}, party went "
                      f"{before['karma']} -> {after['karma']}")
    out["seen_karma"] = line[0]

    # caught again the same game day: the trooper attacks the friend's character
    go_to(host, d2, host, friend)
    if locks_of(host).get(d2, {}).get("open") == "1":
        print("host closes", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
        wait_lock(host, friend, d2, ("0", "0"), 10, "closed by the host")
    print("host locks", d2, "again", host.lab.ask(f"on {d2} lock 25"), flush=True)
    wait_lock(host, friend, d2, ("1", "0"), 10, "locked again by the host")
    line, before, after = owned_pick(host, friend, d2, "an owned lock, seen again", trooper)
    if not line[2]:
        raise Failure(f"locks scenario: caught again the same day, but the trooper didn't attack ({line})")
    out["attack"] = True
    for w in witness:   # end the fight before the last comparison
        ref = w.split(" ", 1)[1]
        print("host takes the trooper away:", host.lab.ask(f"on {ref} disable"), host.lab.ask(f"on {ref} markfordelete"),
              flush=True)
    wait_quiet(host, friend, 6)


def scenario_locks(host, friend, args, watch):
    """The host's game decides doors, locks, terminals and quests; the friend's shows them. Each player opens and
    closes a door and the host locks and unlocks one (the friend's console lock and unlock are refused); each
    player picks a lock and the friend hacks a terminal (the host's game opens it and pays the XP); the friend's
    console SetStage is refused, a quest stage from a script of the game's near the friend is run by the host's
    game, and a forged one is refused; the host's own SetStage shows in both. States and XP must match."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 8)
    # 1. quests, at the start
    found = [v for k, v in parse_items(friend.lab.ask("labstate questscripts")).items() if k.startswith("qs ")]
    print("scripts near the friend that name a quest the host runs:", found, flush=True)
    if not found:
        raise Failure("locks scenario: no object script near the friend names a quest the host runs")
    q = found[0]
    quest, stage, nxt = q["quest"], int(q["stage"]), int(q["next"])
    if quest_stage(host, quest) != stage:
        raise Failure(f"locks scenario: quest {quest} at stage {quest_stage(host, quest)} in the host's game, "
                      f"{stage} in the friend's")
    print("friend's console sets", quest, "stage", nxt, friend.lab.ask(f"setstage {quest} {nxt}"), flush=True)
    wait_quiet(host, friend, 4)
    wait_stage(host, friend, quest, stage, 10, "after the friend's console SetStage (refused)")
    other = next(k.split(" ", 1)[1] for k in parse_items(friend.lab.ask("labstate npcs"))
                 if k.startswith("npc ") and k.split(" ", 1)[1] != q["source"])
    print("a forged one (the script on a reference that doesn't carry it):",
          friend.lab.ask(f"labquest {q['script']} {other} {quest} {nxt}"), flush=True)
    wait_quiet(host, friend, 4)
    wait_stage(host, friend, quest, stage, 10, "after a forged quest command (refused)")
    print(f"friend's script {q['script']} on {q['source']} sets {quest} stage {nxt}:",
          friend.lab.ask(f"labquest {q['script']} {q['source']} {quest} {nxt}"), flush=True)
    wait_stage(host, friend, quest, nxt, 15, "set by the friend's script, run by the host's game")
    args.extra["quest"] = {"quest": quest, "from": stage, "to": nxt, "script": q["script"], "source": q["source"]}
    q2 = next((x for x in found if x["quest"] != quest), None)
    if q2:
        print(f"host's console sets {q2['quest']} stage {q2['next']}:",
              host.lab.ask(f"setstage {q2['quest']} {q2['next']}"), flush=True)
        wait_stage(host, friend, q2["quest"], int(q2["next"]), 15, "set by the host")

    # the start (Primm) has no door that stays in its cell, nor a terminal: both go into the Lucky 38 suite
    for c in (host, friend):
        print(f"{c.role} goes to {SUITE}:", c.lab.ask(f"coc {SUITE}"), flush=True)
    for c in (host, friend):
        c.wait_status(r"world loaded.*co-op", 120, f"{c.role} in {SUITE}")
    wait_quiet(host, friend, 10)
    h, f = locks_of(host), locks_of(friend)
    print("host's locks:", h, flush=True)
    print("friend's locks:", f, flush=True)
    both = sorted(set(h) & set(f))
    doors = [r for r in both if h[r].get("kind") == "door" and h[r].get("away") == "0" and h[r].get("key") == "0"
             and h[r].get("locked") == "0"]
    terminals = [r for r in both if h[r].get("kind") == "terminal"]
    print(f"doors {doors}, terminals {terminals}", flush=True)
    if len(doors) < 3:
        raise Failure(f"locks scenario: fewer than three plain unlocked doors in {SUITE} ({doors})")
    d1, d2, d3 = doors[:3]
    args.extra["refs"] = {"doors": [d1, d2, d3]}

    # 2. doors: each player opens and closes one; the other game shows it
    go_to(friend, d1, host, friend)
    print("friend opens", d1, friend.lab.ask(f"on {d1} activate player"), flush=True)
    wait_lock(host, friend, d1, ("0", "1"), 10, "opened by the friend")
    go_to(friend, d1, host, friend)   # the door swinging open can push a player standing in it
    print("friend closes", d1, friend.lab.ask(f"on {d1} activate player"), flush=True)
    wait_lock(host, friend, d1, ("0", "0"), 10, "closed by the friend")
    go_to(host, d2, host, friend)
    print("host opens", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
    wait_lock(host, friend, d2, ("0", "1"), 10, "opened by the host")
    go_to(host, d2, host, friend)
    print("host closes", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
    wait_lock(host, friend, d2, ("0", "0"), 10, "closed by the host")

    # 3. locks: the host locks and unlocks; the friend's own console lock and unlock are not the friend's to do
    print("host locks", d1, host.lab.ask(f"on {d1} lock 25"), flush=True)
    wait_lock(host, friend, d1, ("1", "0"), 10, "locked by the host")
    print("friend unlocks it by console", friend.lab.ask(f"on {d1} unlock"), flush=True)
    wait_quiet(host, friend, 3)
    wait_lock(host, friend, d1, ("1", "0"), 10, "after the friend's console unlock (refused)")
    print("friend's game opens it alone", friend.lab.ask(f"labdoor {d1} 1"), flush=True)
    wait_quiet(host, friend, 3)
    wait_lock(host, friend, d1, ("1", "0"), 10, "after the friend opened it while locked here (refused)")
    print("friend locks", d3, "by console", friend.lab.ask(f"on {d3} lock 25"), flush=True)
    wait_quiet(host, friend, 3)
    wait_lock(host, friend, d3, ("0", "0"), 10, "after the friend's console lock (refused)")
    print("host unlocks", d1, host.lab.ask(f"on {d1} unlock"), flush=True)
    wait_lock(host, friend, d1, ("0", "0"), 10, "unlocked by the host")

    # 4. picks: each player picks a lock the host locked; the host's game opens it and pays the XP
    print("host locks", d1, "and", d2, host.lab.ask(f"on {d1} lock 25"), host.lab.ask(f"on {d2} lock 25"), flush=True)
    wait_lock(host, friend, d1, ("1", "0"), 10, "locked by the host")
    wait_lock(host, friend, d2, ("1", "0"), 10, "locked by the host")
    start = wait_party_match(host, friend, 10, "the start")
    print("friend picks", d1, friend.lab.ask(f"labpick {d1}"), flush=True)
    wait_lock(host, friend, d1, ("0", "1"), 12, "picked by the friend")
    after = wait_party_match(host, friend, 10, "the friend's pick")
    print("  party:", start, "->", after, flush=True)
    if after["xp"] <= start["xp"]:
        raise Failure(f"locks scenario: the host's game paid no XP for the friend's pick ({start} -> {after})")
    args.extra["xp_for_the_friends_pick"] = after["xp"] - start["xp"]
    go_to(host, d2, host, friend)
    print("host picks", d2, host.lab.ask(f"labpick {d2}"), flush=True)
    wait_lock(host, friend, d2, ("0", "1"), 12, "picked by the host")
    after2 = wait_party_match(host, friend, 10, "the host's pick")
    args.extra["xp_for_the_hosts_pick"] = after2["xp"] - after["xp"]
    if after2["xp"] <= after["xp"]:
        raise Failure(f"locks scenario: no XP for the host's pick ({after} -> {after2})")

    # a pick of a lock locked in the friend's game alone: refused, no XP
    go_to(friend, d3, host, friend)
    print("friend locks", d3, "in its game alone:", friend.lab.ask(f"on {d3} lock 25"),
          "and picks it at once:", friend.lab.ask(f"labpick {d3}"), flush=True)
    wait_quiet(host, friend, 4)
    wait_lock(host, friend, d3, ("0", None), 10, "after a pick of a lock the host's game hasn't locked")
    after3 = wait_party_match(host, friend, 10, "the refused pick")
    if after3["xp"] != after2["xp"]:
        raise Failure(f"locks scenario: XP paid for a pick of a lock the host's game hasn't locked ({after2} -> "
                      f"{after3})")

    # 5. terminals: the friend hacks one the host locked
    if terminals:
        t = terminals[0]
        args.extra["refs"]["terminal"] = t
        if h[t].get("locked") == "0":
            print("host locks terminal", t, host.lab.ask(f"on {t} lock 2"), flush=True)   # a terminal's lock is its tier
        wait_lock(host, friend, t, ("locked", "0"), 10, "locked in the host's game")
        go_to(friend, t, host, friend)
        before = wait_party_match(host, friend, 10, "before the hack")
        print("friend hacks", t, friend.lab.ask(f"labhack {t}"), flush=True)
        wait_lock(host, friend, t, ("0", "0"), 12, "hacked by the friend")
        hacked = wait_party_match(host, friend, 10, "the friend's hack")
        if hacked["xp"] <= before["xp"]:
            raise Failure(f"locks scenario: the host's game paid no XP for the friend's hack ({before} -> {hacked})")
        args.extra["xp_for_the_friends_hack"] = hacked["xp"] - before["xp"]
    else:
        args.extra["terminal"] = "none near the start"
        print("no terminal near the start: hack not tested here", flush=True)

    # 6. owned locks: the host's game charges the friend's pick as the lockpicking screen charges its own player's
    owned_locks(host, friend, args, d2, d3)

    sample(host, friend, args, watch, 8)
    wait_party_match(host, friend, 10, "the end")
    for c in (host, friend):
        refused = len(re.findall(r"Locks: .* stays as it is here|Doors: .* not done here|Quests: .*: (?:not from|that "
                                 r"script|what ran|they aren't|no such stage)", c.log_text()))
        print(f"{c.role}'s log: {refused} refusals", flush=True)
    watch.compared.add("locks")


# the friend crash at +52B276 (wiki: "Far-area leftovers"): a Legion Mongrel patrols to its linked ref, a Recruit
# Legionary; switching the Legionary off (as the friend does to put in its copy of the host's roll) leaves the dog
# travelling to a patrol point that is gone
PATROL_CELL = (14, -9)
PATROL_DOG, PATROL_POINT = "0012542C", "001252F9"


def scenario_patrolgone(host, friend, args, watch):
    """Both games stand by the dog and its Legionary; the friend's game switches the Legionary off and on again
    (Disable, as the mod's copy does) until --seconds run out. Fails on a crash."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    for c in (host, friend):
        c.lab.ask(f"cow WastelandNV {PATROL_CELL[0]} {PATROL_CELL[1]}")
    sample(host, friend, args, watch, 15)
    end = time.time() + args.seconds
    times = 0
    while time.time() < end:
        print("friend:", friend.lab.ask(f"on {PATROL_POINT} disable"), flush=True)
        times += 1
        sample(host, friend, args, watch, 20)
        friend.lab.ask(f"on {PATROL_POINT} enable")
        sample(host, friend, args, watch, 10)
    args.extra["patrol_point_switched_off"] = times
    watch.compared.add("patrolgone")


def find_line(copy, kind):
    """A game line whose result script does only <kind> (labfindline): (line id, end flag, description)."""
    reply = copy.lab.ask(f"labfindline {kind}")
    m = re.match(r"line ([0-9A-F]{8}) end=(\d)", reply)
    if not m:
        raise Failure(f"dialogue scenario: no {kind} line in the game data ({reply})")
    return m.group(1), m.group(2), reply


def player_items(copy):
    """The player's items in its own game (labstate box on the player): {item: count}."""
    reply = copy.lab.ask("labstate box 14")
    return {m.group(1): int(m.group(2)) for m in re.finditer(r"item ([0-9A-F]{8}) x(-?\d+)", reply)}


def item_change(before, after):
    return {k: after.get(k, 0) - before.get(k, 0) for k in set(before) | set(after) if after.get(k, 0) != before.get(k, 0)}


def calm_shared_npc(host, friend, used):
    """An NPC both games have, alive and shown near the friend, that fights no one in the host's game."""
    for key, v in living_shared(friend):
        if key in used or key.startswith("FF"):
            continue
        if host.lab.ask(f"labtarget {key}") == "none":
            return key, v
    raise Failure("dialogue scenario: no calm NPC both games have near the friend")


def friend_player_id(friend):
    ids = re.findall(r"Joined .* as player (\d+)", friend.log_text())
    return ids[-1] if ids else "1"


def scenario_dialogue(host, friend, args, watch):
    """The host's game decides dialogue results. Each player says a line whose result script gives the player items
    to an NPC both games have: the items must reach the player who said it, once, and nobody else. Then each says a
    line whose result script starts a fight with the player: in the host's game the NPC must go for the player who
    said it (the friend's stand-in for the friend), not the host. The friend says a line that gives and equips an
    item: the friend must wear it, the host not. The friend's game must run neither line's script
    itself (its log), and the host's game must run each of the friend's lines once."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 10)
    item_line, item_end, item_text = find_line(host, "item")
    combat_line, combat_end, combat_text = find_line(host, "combat")
    print("item line:", item_text, flush=True)
    print("combat line:", combat_text, flush=True)
    args.extra["lines"] = {"item": item_text, "combat": combat_text}

    used = set()
    key, v = calm_shared_npc(host, friend, used)
    gains = {}
    for who, other in ((host, friend), (friend, host)):
        before_who, before_other = player_items(who), player_items(other)
        print(f"{who.role} says the item line to {v.get('name')} {key}:",
              who.lab.ask(f"labline {key} {item_line} {item_end}"), flush=True)
        sample(host, friend, args, watch, 6)
        got, other_got = item_change(before_who, player_items(who)), item_change(before_other, player_items(other))
        print(f"{who.role} got {got}; {other.role} got {other_got}", flush=True)
        if not got:
            raise Failure(f"dialogue scenario: the item line said by the {who.role} gave the {who.role} nothing")
        if other_got:
            raise Failure(f"dialogue scenario: the item line said by the {who.role} changed the {other.role}'s "
                          f"items ({other_got})")
        gains[who.role] = got
    if gains["host"] != gains["friend"]:
        raise Failure(f"dialogue scenario: the same line gave the host {gains['host']} and the friend "
                      f"{gains['friend']}")
    args.extra["item_line_gave"] = gains

    targets = {}
    for who, expect in ((host, "host"), (friend, f"player {friend_player_id(friend)}")):
        key, v = calm_shared_npc(host, friend, used)
        used.add(key)
        print(f"{who.role} says the combat line to {v.get('name')} {key}:",
              who.lab.ask(f"labline {key} {combat_line} {combat_end}"), flush=True)
        target, end = "none", time.time() + 8
        while target == "none" and time.time() < end:
            host.check_alive()
            friend.check_alive()
            time.sleep(0.5)
            target = host.lab.ask(f"labtarget {key}")
        print(f"in the host's game {key} goes for: {target} (should be {expect})", flush=True)
        targets[who.role] = target
        if target != expect:
            raise Failure(f"dialogue scenario: the combat line said by the {who.role} made {key} go for {target} "
                          f"in the host's game, not {expect}")
        print("stop the fight:", host.lab.ask(f"on {key} stopcombat"), flush=True)
        sample(host, friend, args, watch, 8)
    args.extra["combat_line_targets"] = targets

    # a line that gives the player an item and equips it: said by the friend, the host's game sends both to the
    # friend's game, which must then wear it (a Pip-Boy-slot item equipped through the game's equip queue closed
    # it: wiki, "Dialogue decided by the host"), and the host must not
    want_here = ["nothing", "nothing"]
    friend_worn = friend.lab.ask("labworn").split()[1:]
    m, equip_reply = None, "none"
    for skip in range(10):   # one whose item the friend doesn't wear yet
        equip_reply = host.lab.ask(f"labfindline equip {skip}")
        m = re.match(r"line ([0-9A-F]{8}) end=(\d).* equips=([0-9A-F]{8})", equip_reply)
        if not m or m.group(3) not in friend_worn:
            break
    if m and m.group(3) not in friend_worn:
        equip_line, equip_end, equip_item = m.groups()
        key, v = calm_shared_npc(host, friend, used)
        used.add(key)
        print("equip line:", equip_reply, flush=True)
        host_worn = host.lab.ask("labworn").split()[1:]
        print(f"friend says the equip line to {v.get('name')} {key}:",
              friend.lab.ask(f"labline {key} {equip_line} {equip_end}"), flush=True)
        worn, end = [], time.time() + 8
        while equip_item not in worn and time.time() < end:
            sample(host, friend, args, watch, 1)
            worn = friend.lab.ask("labworn").split()[1:]
        sample(host, friend, args, watch, 4)
        host_after = host.lab.ask("labworn").split()[1:]
        print(f"friend wears {worn}; host wore {host_worn}, now {host_after}", flush=True)
        args.extra["lines"]["equip"] = equip_reply
        args.extra["equip_line_worn"] = {"friend": equip_item in worn, "host": equip_item in host_after}
        if equip_item not in worn:
            raise Failure(f"dialogue scenario: the equip line said by the friend didn't make the friend wear "
                          f"{equip_item} ({worn})")
        if equip_item in host_after and equip_item not in host_worn:
            raise Failure(f"dialogue scenario: the equip line said by the friend made the host wear {equip_item}")
        ran = re.findall(r"Dialogue: our line .* run here: (.*?) \(", friend.log_text())
        want_here.append(ran[-1] if ran else "?")
    else:
        print("no equip line in the game data:", equip_reply, flush=True)

    # a line with ifs, whose topic or message part the friend's game runs and the rest the host's: its script runs
    # in both games, each with the other's part masked, and neither may stop or crash
    branch_reply = friend.lab.ask("labfindline branch")
    if branch_reply.startswith("line "):
        branch_line, branch_end = branch_reply.split()[1], branch_reply.split()[2].split("=")[1]
        key, v = calm_shared_npc(host, friend, used)
        used.add(key)
        print("branch line:", branch_reply, flush=True)
        print(f"friend says the branch line to {v.get('name')} {key}:",
              friend.lab.ask(f"labline {key} {branch_line} {branch_end}"), flush=True)
        sample(host, friend, args, watch, 8)
        want_here.append("its screen, topic or message part")
        args.extra["lines"]["branch"] = branch_reply
        # the branch line found so far equips the Pimp-Boy 3 Billion, a Pip-Boy-slot item: the friend must wear it
        m = re.search(r" equips=([0-9A-F]{8})", branch_reply)
        if m and m.group(1) != "00000000":
            worn = friend.lab.ask("labworn").split()[1:]
            print(f"friend wears {worn} after the branch line (it equips {m.group(1)})", flush=True)
            args.extra["branch_line_worn"] = m.group(1) in worn
            if m.group(1) not in worn:
                raise Failure(f"dialogue scenario: the branch line said by the friend didn't make the friend wear "
                              f"{m.group(1)} ({worn})")
    else:
        print("no branch line in the game data:", branch_reply, flush=True)

    said = len(re.findall(r"Dialogue: our line .* sent to the host's game", friend.log_text()))
    ran_here = re.findall(r"Dialogue: our line .* run here: (.*?) \(", friend.log_text())
    ran_for_friend = len(re.findall(r"Dialogue: ran .*'s line ", host.log_text()))
    print(f"friend said {said} lines, ran here: {ran_here}; the host ran {ran_for_friend} of the friend's",
          flush=True)
    if said != len(want_here) or ran_for_friend != len(want_here) or ran_here != want_here:
        raise Failure(f"dialogue scenario: the friend said {said} lines (run here: {ran_here}), the host ran "
                      f"{ran_for_friend}; want {len(want_here)}, {want_here}, {len(want_here)}")
    watch.compared.add("dialogue")


ITEM = "000CCEF2"   # Super Stimpak: none lie around the start save at Primm, and it has no condition
ITEMS_EACH = 10
CAPS = "0000000F"
ITEMS_SETTLE = 3.0   # seconds the counts must hold once they agree
ITEMS_WAIT = 20.0


def item_count_in(copy, ref):
    m = re.search(rf"item {ITEM} x(\d+)", copy.lab.ask(f"labstate box {ref}"))
    return int(m.group(1)) if m else 0


def item_counts(copy, box=None, body=None):
    """The test item in this game: in our player's inventory, lying near us, in the container and the body."""
    r = parse_items(copy.lab.ask(f"labstate items {ITEM}"))
    world = {k.split(" ", 1)[1]: v for k, v in r.items() if k.startswith("world ")}
    out = {"inv": int(r.get(f"inv {ITEM}", {}).get("count", 0)), "world": sum(int(v["count"]) for v in world.values()),
           "refs": world}
    if box:
        out["box"] = item_count_in(copy, box)
    if body:
        out["body"] = item_count_in(copy, body)
    return out


def at_once(*calls):
    """Runs (copy, line) pairs together, so that neither game hears of the other's first."""
    replies = [None] * len(calls)

    def one(i, copy, line):
        replies[i] = copy.lab.ask(line)
    threads = [threading.Thread(target=one, args=(i, c, l)) for i, (c, l) in enumerate(calls)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    return replies


class ItemBook:
    """Every test item is in one player's inventory, or lies in the host's world, container or body: the total never
    changes, and the friend's game shows the same world, container and body counts as the host's."""

    def __init__(self, host, friend, total):
        self.host, self.friend, self.total = host, friend, total
        self.places = {"host": {}, "friend": {}}
        self.failed = []
        self.steps = []

    def where(self, name, host_ref, friend_ref):
        self.places["host"][name] = host_ref
        self.places["friend"][name] = friend_ref

    def counts(self):
        return item_counts(self.host, **self.places["host"]), item_counts(self.friend, **self.places["friend"])

    def problems(self, h, f):
        out = []
        held = h["inv"] + f["inv"] + h["world"] + h.get("box", 0) + h.get("body", 0)
        if held != self.total:
            out.append(f"{held} in all, should be {self.total}")
        for k in ("world", "box", "body"):
            if h.get(k) != f.get(k):
                out.append(f"{k}: host {h.get(k)}, friend {f.get(k)}")
        hosts = [v.get("host") for v in f["refs"].values()]
        twice = {x for x in hosts if x and x != "00000000" and hosts.count(x) > 1}
        if twice:
            out.append(f"the friend shows the host's {sorted(twice)} more than once")
        return out

    def step(self, what, *calls, seconds=ITEMS_WAIT):
        replies = at_once(*calls) if len(calls) > 1 else calls[0][0].lab.ask(calls[0][1])
        print(f"items: {what}: {replies}", flush=True)
        end, agreed_at, last = time.time() + seconds, None, []
        while True:
            self.host.check_alive()
            self.friend.check_alive()
            h, f = self.counts()
            last = self.problems(h, f)
            if not last:
                agreed_at = agreed_at or time.time()
                if time.time() - agreed_at >= ITEMS_SETTLE:
                    break
            else:
                agreed_at = None
            if time.time() > end:
                break
            time.sleep(0.5)
        row = {"step": what, "host": {k: v for k, v in h.items() if k != "refs"},
               "friend": {k: v for k, v in f.items() if k != "refs"}}
        if last:
            row["problems"] = last
            self.failed.append(f"{what}: " + "; ".join(last))
            print(f"items: FAILED after {what}: {'; '.join(last)}", flush=True)
            # carry on from what the games hold now, so that each later step is judged on its own
            self.total = h["inv"] + f["inv"] + h["world"] + h.get("box", 0) + h.get("body", 0)
        self.steps.append(row)
        return h, f


def scenario_items(host, friend, args, watch):
    """Items move between the players, the world, a container and a body; the host's game decides each move and the
    friend's shows it. Each player drops, picks up, puts in and takes out, alone and both at once on the same item.
    After each step the counts must match in both games, with nothing doubled or lost."""
    for c in (host, friend):
        c.lab.ask("tgm")
        print(f"{c.role} gets {ITEMS_EACH}:", c.lab.ask(f"player.additem {ITEM} {ITEMS_EACH}"), flush=True)
    time.sleep(3)
    h, f = item_counts(host), item_counts(friend)
    book = ItemBook(host, friend, h["inv"] + f["inv"] + h["world"])
    args.extra["item_steps"] = book.steps
    book.step("start", (host, "note items start"))

    # the world: drops and pick-ups, one item at a time
    for who in (host, host, friend, friend):
        book.step(f"{who.role} drops 1", (who, f"player.drop {ITEM} 1"))
    h, f = book.counts()
    if h["refs"]:
        book.step("host picks one up", (host, f"activate {list(h['refs'])[-1]}"))
    h, f = book.counts()
    if f["refs"]:
        book.step("friend picks one up", (friend, f"activate {next(iter(f['refs']))}"))
    h, f = book.counts()
    both = [(k, v["host"]) for k, v in f["refs"].items() if v.get("host") in h["refs"]]
    if both:
        ours, theirs = both[0]
        book.step("both pick up the same one at once", (host, f"activate {theirs}"), (friend, f"activate {ours}"))
    else:
        book.failed.append("no item lying in both games to pick up at once")
    book.step("host drops 1, friend drops 1 at once", (host, f"player.drop {ITEM} 1"),
              (friend, f"player.drop {ITEM} 1"))
    friend.lab.ask(f"player.drop {ITEM} 1")   # one game's lab channel takes one line at a time
    book.step("friend drops 1 twice in a row", (friend, f"player.drop {ITEM} 1"))
    for who in (host, friend, host, friend):
        refs = book.counts()[0 if who is host else 1]["refs"]
        if refs:
            book.step(f"{who.role} picks one up", (who, f"activate {next(iter(refs))}"))

    # a container both games have (placed in the game's data, not made while playing)
    boxes = [(k.split(" ", 1)[1], float(v["dist"])) for k, v in parse_items(host.lab.ask("labstate boxes")).items()
             if k.startswith("box ") and v.get("locked") == "0" and not k.split(" ", 1)[1].startswith("FF")]
    if not boxes:
        book.failed.append("no unlocked container near the start")
    else:
        box = boxes[0][0]
        print(f"items: container {box}, {boxes[0][1]:.0f} away", flush=True)
        book.where("box", box, box)
        book.step("both look in the container", (host, "note box"))
        for who, n in ((host, 2), (friend, 2), (host, -1), (friend, -1)):
            who.lab.ask(f"activate {box}")
            time.sleep(1)
            book.step(f"{who.role} {'puts' if n > 0 else 'takes'} {abs(n)} {'in' if n > 0 else 'out'}",
                      (who, f"boxmove {box} {ITEM} {n}"))
            who.lab.ask("closemenu")
        have = item_count_in(host, box)
        for who in (host, friend):
            who.lab.ask(f"activate {box}")
        time.sleep(1)
        book.step(f"both take all {have} at once", (host, f"boxmove {box} {ITEM} -{have}"),
                  (friend, f"boxmove {box} {ITEM} -{have}"))
        book.step("both put 1 in at once", (host, f"boxmove {box} {ITEM} 1"), (friend, f"boxmove {box} {ITEM} 1"))
        for who in (host, friend):
            who.lab.ask("closemenu")
        book.step("friend takes 1 with the screen closed", (friend, f"boxmove {box} {ITEM} -1"))

        # trades: goods and caps move together, so the host's game takes both or neither
        def caps():
            def held(c):
                return int(parse_items(c.lab.ask(f"labstate items {CAPS}")).get(f"inv {CAPS}", {}).get("count", 0))
            m = re.search(rf"item {CAPS} x(\d+)", host.lab.ask(f"labstate box {box}"))
            n = re.search(rf"item {CAPS} x(\d+)", friend.lab.ask(f"labstate box {box}"))
            return held(host) + held(friend) + (int(m.group(1)) if m else 0), (m and m.group(1)), (n and n.group(1))

        print("friend gets 200 caps:", friend.lab.ask(f"player.additem {CAPS} 200"), flush=True)
        time.sleep(1)
        for who in (host, friend):
            who.lab.ask(f"activate {box}")
        time.sleep(1)
        book.step("host stocks the container with 2", (host, f"boxmove {box} {ITEM} 2"))
        start = caps()
        for what, calls in (("friend buys 1 for 50 caps", [(friend, f"trade {box} {ITEM} 1 50")]),
                            ("friend buys 1 for 50 caps while the host takes all", [
                                (host, f"boxmove {box} {ITEM} -{max(item_count_in(host, box), 1)}"),
                                (friend, f"trade {box} {ITEM} 1 50")])):
            book.step(what, *calls)
            end = time.time() + ITEMS_WAIT
            while True:
                now = caps()
                problems = ([f"{now[0]} caps in all, should be {start[0]}"] if now[0] != start[0] else []) +                     ([f"caps in the container: host {now[1]}, friend {now[2]}"] if now[1] != now[2] else [])
                if not problems or time.time() > end:
                    break
                time.sleep(1)
            if problems:
                book.failed.append(f"{what}: " + "; ".join(problems))
                print(f"items: FAILED caps after {what}: {'; '.join(problems)}", flush=True)
                start = now
        for who in (host, friend):
            who.lab.ask("closemenu")

    # a body: an NPC the host spawns and kills, so that the friend has a copy
    before = set(parse_items(host.lab.ask("labstate npcs")))
    print("items: host spawns an NPC:", host.lab.ask("player.placeatme 001689C1 1"), flush=True)
    time.sleep(3)
    spawned = [k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs")) if k not in before
               and k.startswith("npc FF")]
    if not spawned:
        book.failed.append("the host's spawned NPC wasn't seen")
    else:
        key = spawned[0]
        print("items: host kills it:", host.lab.ask(f"on {key} kill"), flush=True)
        end, local = time.time() + 20, None
        while time.time() < end and not local:
            v = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}")
            if v and v.get("dead") != "0" and v.get("local"):
                local = v["local"]
            else:
                time.sleep(1)
        if not local:
            book.failed.append(f"the host's body {key} never showed dead in the friend's game")
        else:
            book.where("body", key, local)
            book.step("body: both look", (host, "note body"))
            for who, n in ((host, 2), (friend, 2), (host, -1), (friend, -1)):
                ref = key if who is host else local
                who.lab.ask(f"activate {ref}")
                time.sleep(1)
                book.step(f"body: {who.role} {'puts' if n > 0 else 'takes'} {abs(n)}",
                          (who, f"boxmove {ref} {ITEM} {n}"))
                who.lab.ask("closemenu")
            have = item_count_in(host, key)
            host.lab.ask(f"activate {key}")
            friend.lab.ask(f"activate {local}")
            time.sleep(1)
            book.step(f"body: both take all {have} at once", (host, f"boxmove {key} {ITEM} -{have}"),
                      (friend, f"boxmove {local} {ITEM} -{have}"))
            for who in (host, friend):
                who.lab.ask("closemenu")

    watch.compared.add("items")
    if book.failed:
        raise Failure(f"{len(book.failed)} item steps failed: " + " | ".join(book.failed))


# scenarios that pass or fail on crashes alone; their differences are kept as findings
REPORT_ONLY = {"far", "fargrid", "fightrevive", "patrolgone", "soak", "followload"}
SCENARIOS = {"idle": scenario_idle, "mismatch": scenario_mismatch, "far": scenario_far, "fargrid": scenario_fargrid,
             "levelled": scenario_levelled, "deadhere": scenario_deadhere,
             "fightrevive": scenario_fightrevive, "progress": scenario_progress,
             "scriptkill": scenario_scriptkill, "crashlog": scenario_crashlog,
             "copyhealth": scenario_copyhealth, "patrolgone": scenario_patrolgone,
             "dialogue": scenario_dialogue, "items": scenario_items, "locks": scenario_locks,
             "soak": scenario_soak, "followload": scenario_followload}


def diffs_items(diffs):
    return {k.rsplit(" ", 1)[0] for k in diffs}


FELL_BY = 8000.0   # game units below where an NPC was first seen: under the ground, not down a hill


def note_heights(watch, state, now=None):
    now = time.time() if now is None else now
    me = next((v for k, v in state.items() if k.startswith("me ")), {})
    for key, v in state.items():
        if key.startswith("npc ") and v.get("pos"):
            z = float(v["pos"].split(",")[2])
            seen = {"t": round(now, 1), "pos": v["pos"], "space": v.get("space")}
            first, low = watch.heights.setdefault(key, [z, z])
            if z < low or key not in watch.lows:
                watch.lows[key] = {"low": seen, "before": watch.last_seen.get(key),
                                   "host": {"pos": me.get("pos"), "space": me.get("space")}}
            watch.heights[key][1] = min(low, z)
            watch.last_seen[key] = seen


def fell_through(watch):
    """The host's NPCs that ended up far below where they were first seen."""
    return {k[4:]: [round(first), round(low)] for k, (first, low) in sorted(watch.heights.items())
            if first - low > FELL_BY}


def fell_where(watch):
    """For each NPC that fell through: the sample where it was lowest, the sample before it and where the host was."""
    return {k[4:]: watch.lows.get(k) for k, (first, low) in sorted(watch.heights.items()) if first - low > FELL_BY}


def reloads_without_weapon(host, friend):
    """NPCs that were in a looped reload with no weapon (reload_guard.cpp): each one would have crashed that game."""
    counts = {c.name: len(re.findall(r"reloading one round at a time with no weapon", c.log_text()))
              for c in (host, friend)}
    return {k: v for k, v in counts.items() if v}


def patrols_without_ref(host, friend):
    """NPCs that reached a patrol point that was gone (patrol_guard.cpp): each one would have crashed that game."""
    counts = {c.name: len(re.findall(r"was travelling to a patrol point that is gone", c.log_text()))
              for c in (host, friend)}
    return {k: v for k, v in counts.items() if v}


def far_land(log):
    """The host's far cells' land as its log reports it: at the attach, after the mod loaded it, and 1 s and 5 s
    later (far_cells.cpp). Not ready means the land had no collision in the physics world yet."""
    out = {"attached": 0, "not_ready_at_attach": 0, "loaded": 0, "not_ready_after_loading": 0,
           "looked_later": 0, "not_ready_later": 0}
    for m in re.finditer(r"Far cells: cell -?\d+, -?\d+ land (at attach|after loading|after \d+ ms): (\S+)", log):
        when, ready = m.group(1), m.group(2) in ("ready", "no")   # "no land" counts as ready: nothing to load
        key = {"at attach": "attached", "after loading": "loaded"}.get(when, "looked_later")
        out[key] += 1
        if not ready:
            out[{"attached": "not_ready_at_attach", "loaded": "not_ready_after_loading",
                 "looked_later": "not_ready_later"}[key]] += 1
    return out


def sample(host, friend, args, watch, seconds):
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h = read_state(host, args.quests)
        f = read_state(friend, args.quests)
        diffs = differences(h, f)
        watch.add(diffs, {k for k in set(h) & set(f) if not k.startswith("me ")}, time.time())
        note_heights(watch, h)
        if diffs and watch.trace:
            with open(watch.trace, "a", encoding="utf-8") as t:
                t.write(json.dumps({"t": round(time.time(), 1), "diffs": {k: list(v) for k, v in diffs.items()},
                    "host": {k: h[k] for k in diffs_items(diffs) if k in h},
                    "friend": {k: f[k] for k in diffs_items(diffs) if k in f}}) + "\n")
        time.sleep(args.every)


# ---------------------------------------------------------------- one run


def one_run(args, number, out):
    host, friend = Copy(args.root, "a", "host"), Copy(args.root, "b", "friend")
    result = {"run": number, "scenario": args.scenario, "passed": False}
    args.run_number = number
    args.out_dir = out
    args.extra = {}
    t0 = time.time()
    joined = False
    try:
        host.start()
        host.lab.connect(120)
        host.safe_to_load()
        host.wait_status(r"world not loaded", 180, "the main menu")
        host.lab.ask(f'load "{SAVE_NAME}"')
        host.wait_status(r"world loaded.*co-op hosting", 240, "hosting in a loaded world")

        friend.start()
        friend.lab.connect(120)
        friend.safe_to_load()
        friend.wait_status(r"world not loaded", 180, "the main menu")
        friend.lab.ask(f'load "{SAVE_NAME}"')
        friend.wait_status(r"world loaded.*co-op joined", 300, "joining the host")
        host.wait_status(r"\(1 others\)", 60, "the host seeing the friend")
        joined = True
        time.sleep(args.settle)

        watch = Watch(out / "differences.jsonl")
        SCENARIOS[args.scenario](host, friend, args, watch)
        result["compared"] = len(watch.compared)
        result["lasting_differences"] = {k: list(v) for k, v in sorted(watch.lasting.items())}
        if not watch.compared:
            raise Failure("nothing to compare: no shared state seen in both games")
        if watch.lasting and args.scenario in REPORT_ONLY:
            result["differences_noted"] = result.pop("lasting_differences")
        elif watch.lasting:
            raise Failure(f"{len(watch.lasting)} differences lasted over {LAG_SECONDS:.0f} s")
        result["passed"] = True
    except Failure as e:
        result["failure"] = str(e)
        # a copy that crashes on its own before the two games meet: noted, and the run is tried again (--startup-tries)
        result["startup_crash"] = not joined and any(
            "ERROR CRASH:" in c.log_text() for c in (host, friend))
    finally:
        host.stop()
        friend.stop()
        result.update(args.extra)
        if reloads_without_weapon(host, friend):
            result["reloads_without_weapon"] = reloads_without_weapon(host, friend)
        if patrols_without_ref(host, friend):
            result["patrols_without_ref"] = patrols_without_ref(host, friend)
        result["seconds"] = round(time.time() - t0)
        for c in (host, friend):
            for log in c.folder.glob("NVCoop*"):
                if log.suffix in (".log", ".dmp", ".walk"):
                    shutil.copy2(log, out / f"{c.name}-{log.name}")
                    if log.name.startswith("NVCoop-crash"):
                        log.unlink()   # kept in this run's folder only
        changed = real_changes(args)
        if changed:
            result["passed"] = False
            result["real_folder_changes"] = changed
    return result


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--root", type=Path, required=True)
    p.add_argument("--backup", type=Path, required=True, help="folder holding MyGames-FalloutNV and LocalAppData-FalloutNV")
    p.add_argument("--scenario", default="idle", choices=sorted(SCENARIOS))
    p.add_argument("--runs", type=int, default=1)
    p.add_argument("--seconds", type=float, default=30)
    p.add_argument("--every", type=float, default=0.5)
    p.add_argument("--settle", type=float, default=10)
    p.add_argument("--quests", nargs="*", default=[])
    p.add_argument("--keep-going", action="store_true")
    p.add_argument("--kill-by", choices=("friend", "host"), default="friend", help="levelled scenario: who kills")
    p.add_argument("--startup-tries", type=int, default=6, help="tries after a crash before the games meet")
    p.add_argument("--far-land", choices=("on", "off"), default="on",
                   help="far scenario: the host loads a far cell's land when attaching it (off: left to the game)")
    p.add_argument("--dll", type=Path, help="put this NVCoop.dll into both test copies first")
    p.add_argument("--pair", type=int, default=1, help="which test pair: 1 is --root itself, N is --root/pairN")
    args = p.parse_args()
    args.root = pair_root(args.root, args.pair)
    if not (args.root / "game-a").is_dir():
        sys.exit(f"no test pair at {args.root} (make it with make_pair.py)")
    lock_pair(args.root)

    if args.dll:
        for name in ("a", "b"):
            target = args.root / f"game-{name}" / "Data" / "NVSE" / "Plugins" / "NVCoop.dll"
            target.unlink(missing_ok=True)
            shutil.copy2(args.dll, target)

    before = check_real_folders(args.backup)
    args.snapshot = real_snapshot()
    if before:
        sys.exit("the real folders already differ from the backup; refusing to start: " + ", ".join(before[:5]))
    stamp = time.strftime("%Y%m%d-%H%M%S")
    results = []
    startup_crashes = 0
    for n in range(1, args.runs + 1):
        out = args.root / "runs" / f"{stamp}-{args.scenario}-{n}"
        out.mkdir(parents=True, exist_ok=True)
        r = one_run(args, n, out)
        for again in range(1, args.startup_tries + 1):
            if not r.get("startup_crash") or r.get("real_folder_changes"):
                break
            print(json.dumps(r))
            startup_crashes += 1
            out = args.root / "runs" / f"{stamp}-{args.scenario}-{n}-again{again}"
            out.mkdir(parents=True, exist_ok=True)
            r = one_run(args, n, out)
        (out / "result.json").write_text(json.dumps(r, indent=1), encoding="utf-8")
        results.append(r)
        print(json.dumps(r))
        if r.get("real_folder_changes"):
            print("STOP: the real folders changed", file=sys.stderr)
            break
        if not r["passed"] and not args.keep_going:
            break
    passed = sum(r["passed"] for r in results)
    print(f"{passed} of {len(results)} runs passed ({startup_crashes} startup crashes tried again)")
    sys.exit(0 if passed == len(results) == args.runs else 1)


if __name__ == "__main__":
    main()
