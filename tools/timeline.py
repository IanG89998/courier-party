#!/usr/bin/env python3
"""One timeline of a co-op session from both PCs' marks and logs, on the host's clock. New warnings come first.

  python timeline.py --host <folder> --friend <folder> [--mark 3 | --mark a1b2c3d4] [--rows] [--out timeline.txt]

Each folder is one PC's: its game folder (or a copy of the NVCoop* files from it), its NVCoop-marks folder, or one mark
in it. With marks on both PCs the newest shared one is shown unless --mark says which; --all shows the whole logs.
--known <file> remembers the kinds of warning seen before, so only new ones are listed as new; --learn adds this
session's to it. --run <folder> takes a lab run's folder instead, which holds both games' files. Everything stays on this PC.
"""

import argparse
import bisect
import datetime
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

DAY = 24 * 3600 * 1000
LINE = re.compile(r"^(\d\d):(\d\d):(\d\d)\.(\d\d\d) (DEBUG|INFO|WARN|ERROR) +(.*)")
STARTED = re.compile(r"Clock: this log starts at (\d+) ms UTC, local time is (-?\d+) ms ahead")
OFFSET = re.compile(r"Clock: the host's is ([+-]\d+\.\d+) s from ours")
STATE_ROWS = {"npc", "screen", "me", "player", "door", "item", "missing", "memory", "detail", "hit"}   # not shown line by line
FAR = 300.0      # game units between the two games' places for one NPC
LASTS = 3000     # ms a difference must last
TOO_FAR = "further away than NPCs are shown"   # the mod's words, Npcs::Update
STALE = 65000    # ms after which a row says nothing any more (the recorder tells each again every 60 s)


class Entry:
    __slots__ = ("t", "pc", "level", "text")

    def __init__(self, t, pc, level, text):
        self.t, self.pc, self.level, self.text = t, pc, level, text


class Pc:
    """One PC's part: its lines and rows, on its own clock until `shift` puts them on the host's."""

    def __init__(self, name):
        self.name = name
        self.mark = None
        self.shift = 0
        self.clock_known = name == "host"
        self.offset = 0          # local time minus UTC
        self.entries, self.rows, self.notes, self.videos = [], [], [], []
        self.problems = []


# ---------------------------------------------------------------- reading


def read_log(text, start, offset, clock=False):
    """The log's lines as [t (UTC ms), level, text]. start: a time (UTC ms) at or before the first line; the lines
    hold only the time of day. clock: take the start and the clocks' difference from the log itself."""
    out, shifts, day, last = [], [], None, None
    for line in text.splitlines():
        m = LINE.match(line)
        if not m:
            if out and line.strip():
                out[-1][2] += "\n" + line
            continue
        h, mi, s, ms = (int(x) for x in m.groups()[:4])
        tod = ((h * 60 + mi) * 60 + s) * 1000 + ms
        if day is None:
            local = start + offset
            day = local - local % DAY
            if tod < local % DAY - DAY // 2:
                day += DAY
            elif tod > local % DAY + DAY // 2:
                day -= DAY
        elif last is not None and tod < last - DAY // 2:
            day += DAY
        last = tod
        out.append([day + tod - offset, m.group(5), m.group(6)])
        if clock and (found := OFFSET.search(m.group(6))):
            shifts.append((out[-1][0], round(float(found.group(1)) * 1000)))
    return out, shifts


def read_rows(path):
    rows, bad = [], 0
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            try:
                row = json.loads(line)
                rows.append((int(row.pop("t")), str(row.pop("k")), row))
            except (ValueError, KeyError, TypeError, AttributeError):
                bad += 1
    return rows, bad


def marks_in(folder):
    """{id: (folder, mark.json)} for one PC's folder, its marks folder or a mark."""
    folder = Path(folder)
    found = [folder / "mark.json"] if (folder / "mark.json").is_file() else \
        sorted(folder.glob("*/mark.json")) or sorted(folder.glob("*marks/*/mark.json"))
    marks = {}
    for f in found:
        try:
            m = json.loads(f.read_text(encoding="utf-8"))
            marks[m["id"]] = (f.parent, m)
        except (ValueError, KeyError, OSError) as e:
            print(f"left out {f}: {e}", file=sys.stderr)
    return marks


def pick(host, friend, want):
    """The mark to show from each PC (either may be None): the wanted one, or the newest both have, or the newest. One
    a crash cut short, or a freeze, has no partner with its ID: the other PC's whose minutes overlap is taken."""
    def newest(marks):
        return max(marks.values(), key=lambda m: m[1]["at_ms"]) if marks else None

    def matches(m):
        return m["id"] == want.lower() or str(m["number"]) == want

    if want:
        h = newest({k: v for k, v in host.items() if matches(v[1])})
        f = newest({k: v for k, v in friend.items() if matches(v[1])})
    else:
        shared = set(host) & set(friend)
        if shared:
            best = max(shared, key=lambda k: host[k][1]["at_ms"])
            return host[best], friend[best]
        h, f = newest(host), newest(friend)
        if h and f:
            if on_host_clock(f[1], f[1]["at_ms"]) >= h[1]["at_ms"]:
                h = None
            else:
                f = None
    if h and not f:
        f = partner(h, friend)
    elif f and not h:
        h = partner(f, host)
    return h, f


def on_host_clock(mark, ms):
    return ms + (mark["clock"]["add_for_host_ms"] if mark["clock"]["known"] else 0)


def partner(mark, others):
    a0, a1 = (on_host_clock(mark[1], mark[1][k]) for k in ("from_ms", "to_ms"))
    best, most = None, 0
    for other in others.values():
        b0, b1 = (on_host_clock(other[1], other[1][k]) for k in ("from_ms", "to_ms"))
        overlap = min(a1, b1) - max(a0, b0)
        if other[1]["id"] == mark[1]["id"]:
            return other
        if overlap > most:
            best, most = other, overlap
    return best


def load_mark(name, found):
    pc = Pc(name)
    folder, m = found
    pc.mark = m
    pc.offset = m["local_minus_utc_ms"]
    pc.shift = m["clock"]["add_for_host_ms"] if m["clock"]["known"] else 0
    pc.clock_known = m["clock"]["known"]
    log = folder / "log.txt"
    if log.is_file():
        lines, _ = read_log(log.read_text(encoding="utf-8", errors="replace"), m["from_ms"], pc.offset)
        pc.entries = [Entry(t + pc.shift, name, level, text) for t, level, text in lines]
    else:
        pc.problems.append("no log.txt")
    if (folder / "rows.jsonl").is_file():
        rows, bad = read_rows(folder / "rows.jsonl")
        pc.rows = [(t + pc.shift, k, r) for t, k, r in rows]
        if bad:
            pc.problems.append(f"{bad} rows can't be read")
    if (folder / "notes.txt").is_file():
        pc.notes = [n for n in (folder / "notes.txt").read_text(encoding="utf-8", errors="replace").splitlines() if n]
    pc.videos = [(t + pc.shift, length, f) for t, length, f in videos_in(folder)]
    if m.get("ended"):
        pc.problems.append(f"the game ended before the mark did ({m['ended']})")
    return pc


def load_logs(name, folder, prefix="*"):
    """The whole logs and what the recorder still has, from a game folder or a copy of its files."""
    pc = Pc(name)
    logs = sorted((p for p in Path(folder).glob(prefix + "NVCoop*.log") if "crash" not in p.name),
                  key=lambda p: ("previous" not in p.name, p.stat().st_mtime))
    for log in logs:
        text = log.read_text(encoding="utf-8", errors="replace")
        first = STARTED.search(text)
        if first:
            start, pc.offset = int(first.group(1)), int(first.group(2))
        else:
            start = int(log.stat().st_mtime * 1000) - 6 * 3600 * 1000
            pc.offset = int(datetime.datetime.now().astimezone().utcoffset().total_seconds() * 1000)
            pc.problems.append(f"{log.name} has no start time: its day is a guess")
        lines, shifts = read_log(text, start, pc.offset, clock=True)
        if name != "host":
            pc.clock_known = pc.clock_known or bool(shifts)
            if shifts:
                pc.shift = shifts[-1][1]
        times = [t for t, _ in shifts]
        for t, level, line in lines:
            # the last measure before the line; the first one for what came before it
            at = max(0, bisect.bisect_right(times, t) - 1)
            pc.entries.append(Entry(t + (shifts[at][1] if shifts and name != "host" else 0), name, level, line))
    for rows_file in sorted(Path(folder).glob(prefix + "NVCoop-recent*/rows-*.jsonl")) + sorted(Path(folder).glob("rows-*.jsonl")):
        rows, _ = read_rows(rows_file)
        pc.rows += [(t + (pc.shift if name != "host" else 0), k, r) for t, k, r in rows]
    if not logs:
        pc.problems.append(f"no NVCoop logs in {folder}")
    return pc


def videos_in(folder):
    """[(start, length, file)] of a mark's pieces of video: the names say when they start (that PC's clock) and how long."""
    found = []
    for f in Path(folder).glob("video/*.mp4"):
        if m := re.fullmatch(r"(\d{13})-(\d+)\.mp4", f.name):
            found.append((int(m.group(1)), int(m.group(2)), f))
    return sorted(found)


# ---------------------------------------------------------------- comparing


def shape(text):
    """A warning without its numbers and names, so the same kind is counted as one."""
    text = text.splitlines()[0]
    text = re.sub(r"\"[^\"]*\"", '"…"', text)
    text = re.sub(r"\b[0-9A-F]{8}\b", "ID", text)
    text = re.sub(r"[A-Z][\w'.-]*(?: [A-Z][\w'.-]*)* \(ID\)", "NAME (ID)", text)
    return re.sub(r"-?\d+(?:[.,]\d+)*", "N", text)


def warnings(pcs, known):
    """[(new, count, pcs, first entry, shape)], new ones first, then by how often."""
    kinds = defaultdict(list)
    for pc in pcs:
        for e in pc.entries:
            if e.level in ("WARN", "ERROR"):
                kinds[shape(e.text)].append(e)
    out = [(s not in known, len(es), sorted({e.pc for e in es}), min(es, key=lambda e: e.t), s)
           for s, es in kinds.items()]
    return sorted(out, key=lambda w: (not w[0], w[3].level != "ERROR", -w[1], w[4]))


def npc_problem(h, f):
    """How two games' rows for one NPC differ, or None. The friend's own NPCs aren't the host's to compare."""
    if f.get("state") in ("off",):
        return None
    if f.get("state") == "held":
        return "held in the friend's game: the host doesn't share it"
    if bool(h.get("dead")) != bool(f.get("dead")):
        return "dead in the " + ("host's" if h.get("dead") else "friend's") + " game only"
    if h.get("space") != f.get("space"):
        return "in another place"
    apart = ((h["x"] - f["x"]) ** 2 + (h["y"] - f["y"]) ** 2) ** 0.5
    if apart > FAR and not h.get("dead"):
        return "in another spot"
    if abs(h["z"] - f["z"]) > FAR:
        return "at another height"
    if h.get("max") and abs(h.get("hp", 0) - f.get("hp", 0)) > max(5, 0.1 * h["max"]):
        return "with other health"
    if h.get("weapon") != f.get("weapon") and not h.get("dead"):
        return "with another weapon"
    return None


def differences(host, friend):
    """[(from, to, ref, name, what, example)] for what the two games' rows disagree on for LASTS or longer."""
    events = sorted([(t, "h", k, r) for t, k, r in host.rows if k in ("npc", "door")] +
                    [(t, "f", k, r) for t, k, r in friend.rows if k in ("npc", "door", "missing")], key=lambda e: e[0])
    last = {"h": {}, "f": {}}
    running, out = {}, []

    def close(key, t):
        since, what, name, example = running.pop(key)
        if t - since >= LASTS:
            out.append((since, t, key[1], name, what, example))

    for t, side, kind, row in events:
        ref = row.get("ref")
        key = ("door" if kind == "door" else "npc", ref)
        last[side][key] = (t, row)
        h, f = last["h"].get(key), last["f"].get(key)
        what, example = None, ""
        if h and f and t - h[0] < STALE and t - f[0] < STALE:
            if "why" in f[1]:
                if f[1]["why"] != TOO_FAR:   # as it should be, and there are always some
                    what = "not shown in the friend's game: " + f[1]["why"]
            elif key[0] == "door":
                if (h[1].get("open") in (1, 2)) != (f[1].get("open") in (1, 2)):
                    what = "open in one game only"
                elif h[1].get("locked") != f[1].get("locked"):
                    what = "locked in one game only"
            else:
                what = npc_problem(h[1], f[1])
            example = f"host {brief(h[1])}; friend {brief(f[1])}"
        name = (h or f)[1].get("name", "") if (h or f) else ""
        if key in running and running[key][1] != what:
            close(key, t)
        if what and key not in running:
            running[key] = (t, what, name, example)
    end = events[-1][0] if events else 0
    for key in list(running):
        close(key, end)
    return sorted(out)


def brief(row):
    parts = []
    if "x" in row:
        parts.append(f"at {row['x']}, {row['y']}, {row['z']}")
    for k in ("hp", "dead", "weapon", "state", "fights", "open", "locked", "why"):
        if row.get(k) not in (None, "", 0) or k == "hp" and k in row:
            parts.append(f"{k} {row[k]}")
    return " ".join(parts)


# ---------------------------------------------------------------- writing


def clock_text(t, offset):
    local = datetime.datetime(1970, 1, 1) + datetime.timedelta(milliseconds=t + offset)
    return local.strftime("%H:%M:%S.") + f"{local.microsecond // 1000:03d}"


def report(host, friend, known, rows=False):
    pcs = [p for p in (host, friend) if p]
    offset = pcs[0].offset
    out = []
    mark = next((p.mark for p in pcs if p.mark), None)
    if mark:
        what = f"Mark {mark['number']}" if mark["number"] else f"Kept by the game itself ({mark['reason']})"
        out.append(f"{what}, by {mark['by']} at {clock_text(on_host_clock(mark, mark['at_ms']), offset)} "
                   f"(ID {mark['id']})")
    out.append("All times are the host's clock.")
    for p in pcs:
        line = f"- {p.name}: {len(p.entries)} log lines, {len(p.rows)} rows"
        if p.name != "host":
            line += f"; its clock is {-p.shift / 1000:+.1f} s from the host's" if p.clock_known else \
                "; ITS CLOCK WAS NEVER MEASURED: its times may be off"
        out.append(line + "".join(f"; {x}" for x in p.problems))
    for name, p in (("host", host), ("friend", friend)):
        if not p:
            out.append(f"- {name}: NOTHING FROM THIS PC")
    if host and friend and host.mark and friend.mark and host.mark["id"] != friend.mark["id"]:
        out.append("- the two are different marks, matched by their times")
    notes = sorted({n for p in pcs for n in p.notes})
    if notes:
        out += ["", "NOTES"] + ["- " + n for n in notes]

    if any(p.videos for p in pcs):
        out += ["", "VIDEO"]
        for p in pcs:
            if not p.videos:
                out.append(f"- {p.name}: none")
                continue
            first, last = p.videos[0], p.videos[-1]
            text = (f"- {p.name}: {len(p.videos)} pieces, {clock_text(first[0], offset)} to "
                    f"{clock_text(last[0] + last[1], offset)}, in {first[2].parent}")
            at = on_host_clock(mark, mark["at_ms"])
            for t, length, f in p.videos:
                if t <= at < t + length:
                    text += f"; the key was pressed {(at - t) / 1000:.1f} s into {f.name}"
            out.append(text)

    listed = warnings(pcs, known)
    for title, new in (("NEW WARNINGS", True), ("WARNINGS SEEN BEFORE", False)):
        some = [w for w in listed if w[0] == new]
        out += ["", f"{title}: {len(some) or 'none'}"]
        for _, count, who, first, _ in some:
            out.append(f"- {count}x {'/'.join(who)}, first {clock_text(first.t, offset)} {first.level}: "
                       f"{first.text.splitlines()[0]}")
    if host and friend and host.rows and friend.rows:
        diffs = differences(host, friend)
        out += ["", f"WHERE THE TWO GAMES DISAGREED FOR {LASTS // 1000} S OR MORE: {len(diffs) or 'nowhere'}"]
        for a, b, ref, name, what, example in diffs:
            out.append(f"- {clock_text(a, offset)} for {(b - a) / 1000:.0f} s: {name + ' ' if name else ''}({ref}) {what} "
                       f"[{example}]")

    out += ["", "TIMELINE"]
    lines = [(e.t, i, e.pc, f"{e.level:5} {e.text}") for p in pcs for i, e in enumerate(p.entries)]
    for p in pcs:
        for i, (t, kind, row) in enumerate(p.rows):
            if kind == "detail":
                lines.append((t, i, p.name, "detail " + str(row.get("text", ""))))
            elif rows or (kind == "hit" and row.get("killed")) or kind not in STATE_ROWS:
                lines.append((t, i, p.name, f"{kind:5} " + " ".join(f"{k}={v}" for k, v in row.items())))
        for t, length, f in p.videos:
            lines.append((t, -1, p.name, f"video {f.name} begins"))
        if p.mark:
            for press in p.mark["presses"]:
                if p is pcs[0]:
                    lines.append((on_host_clock(p.mark, press["at_ms"]), -1, press["by"], "===== PRESSED THE MARK KEY ====="))
    width = max([len(l[2]) for l in lines] or [4])
    for t, _, who, text in sorted(lines, key=lambda l: (l[0], l[2], l[1])):
        out.append(f"{clock_text(t, offset)} {who:{width}} | " + text.replace("\n", "\n" + " " * (width + 13) + " | "))
    return "\n".join(out) + "\n", listed


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", type=Path)
    p.add_argument("--friend", type=Path)
    p.add_argument("--run", type=Path, help="a lab run's folder (tools/lab/runner.py)")
    p.add_argument("--mark", default="", help="a mark's number or ID")
    p.add_argument("--all", action="store_true", help="the whole logs, not one mark")
    p.add_argument("--rows", action="store_true", help="every recorded row in the timeline too")
    p.add_argument("--known", type=Path, help="file with the kinds of warning seen before")
    p.add_argument("--learn", action="store_true", help="add this session's to it")
    p.add_argument("--out", type=Path)
    a = p.parse_args(argv)
    if not a.host and not a.friend and not a.run:
        p.error("give --host, --friend or both, or --run")
    if a.learn and not a.known:
        p.error("--learn needs --known")
    known = Counter(json.loads(a.known.read_text(encoding="utf-8"))) if a.known and a.known.is_file() else Counter()
    host = friend = None
    if a.run and not a.mark:
        host, friend = load_logs("host", a.run, "a-"), load_logs("friend", a.run, "b-")
    elif a.run:
        a.host, a.friend = a.run / "a-marks", a.run / "b-marks"
    if not a.all and not host:
        h, f = pick(marks_in(a.host) if a.host else {}, marks_in(a.friend) if a.friend else {}, a.mark)
        host, friend = h and load_mark("host", h), f and load_mark("friend", f)
        if a.mark and not host and not friend:
            sys.exit(f"no mark {a.mark} in either folder")
    if not host and not friend:
        host = load_logs("host", a.host) if a.host else None
        friend = load_logs("friend", a.friend) if a.friend else None
    text, listed = report(host, friend, known, a.rows)
    if a.out:
        a.out.write_text(text, encoding="utf-8")
        print(text.split("\nTIMELINE")[0] + f"\n\nThe whole timeline: {a.out}")
    else:
        sys.stdout.reconfigure(encoding="utf-8")
        print(text)
    if a.learn:
        for _, count, _, _, s in listed:
            known[s] += count
        a.known.write_text(json.dumps(known, indent=1, ensure_ascii=False), encoding="utf-8")


if __name__ == "__main__":
    main()
