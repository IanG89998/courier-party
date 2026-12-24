"""The full test before an install: every scenario some times, some again with the host's other heap and from a real
save, and hours of Breaker play, on all test pairs of two PCs. It can be stopped and goes on where it was.

    python full_test.py prepare --state DIR --config CONFIG.json --round full|dry|short   the jobs, and how long they take
    python full_test.py run --state DIR        play what is left; ends when all is played. --until 11:30: only what is over by then
    python full_test.py stop --state DIR       nothing more begins, what is running ends; --now: also ends this PC's games;
                                               --here: only this PC, the other one plays on ("resume" takes this PC again)
    python full_test.py table --state DIR      the result so far

The config names what differs from PC to PC (paths, the queue, the other PC); it isn't in the repo. One round has one
build and one copy of the runner, and refuses to go on when either has changed. A pair is taken only while nobody else
waits for one (with --turns: it waits in the queue like everyone).
"""

import argparse
import collections
import hashlib
import json
import re
import shlex
import shutil
import subprocess
import sys
import time
from pathlib import Path

BATCH_MINUTES = 20   # a batch of several runs is no longer than this, so that others get their turn
BATCH_RUNS = 4
RUNS, RISKY_RUNS = 3, 10
BREAKER_BATCH = 30   # minutes
BREAKER_PLAY = 24.5   # minutes of play in one of them (measured on the slower PC, 2026-12-23)
UNKNOWN_MINUTES = 5.0

# scenario | options | dry: other options for one short round | marks (risky = more runs, here = this PC only)
PLAN = """
addloop
aggro
areasweepa
areasweepb
areasweepc
areasweepd
areasweepe
areasweepf
areasweepg
areasweeph
arenaduel
arenaduelhost
arrivebeside | | | risky
artillery
artillerylate
awaymessage
boat | --boat friend
boat | --boat host
batchquery
bodydrag
bodydress
bodyguard
bodyswap | | | risky
boxanswers
bufferfail
cashout
canteen
caught
cellclash | --seconds 90 | | risky
companion
companionsfollow
onlyhere
edgecopies
copydoor
leftcopies
condition
copychurn | --seconds 180 --task-watch on | | risky
copyhealth
copyrace
crashlog
overlaycrash
overlaytable
damfloor
damledge
darkening
deadgroup
deadgun
deadhere | --seconds 60
devicelost
dialogue
disguise
doctor
doorahead
doorflag
downed
errorbox
far | --seconds 90 | | risky
farahead | --seconds 120
farbody
farcompany
fargrid | --seconds 90 | | risky
farground | --seconds 60
farinterior | --seconds 90
farleave
farmem | --mem-part outdoors
farmem | --mem-part interiors
farplanes | | | risky
farreload | | | risky
fartight | --seconds 120 --host-moves | | risky
fellout
fightrevive
floorclip
floormany
followload | --seconds 200 | | risky
freeditem
freeduser
stripgates
friendareas
friendprogress
friendrooms
friendstays
friendtalks
gatebattle | --battle moore
gatebattle | --battle caesar
gatebattle | --battle lucius
gatebattle | --battle house
gatebattle | --battle yesman
gatedeadmoney
gatejed
gateuse | --gates satellite,villa,zion
gateuse | --gates fountain,divide
gatezion | --ending marys
gatezion | --ending pine
globedrop
gomorrah
gonegroup
gridpush | --seconds 90 | | risky
groupquests
guarddoor
talkhit
halfloaded | | | risky
healthbar
hiddenkill
hiddenvalley
hostdeaths
hostscenes
idle | --seconds 60
idlepair
implants
instep
itemload
itemmoves
items
latehelmet
leavecopies
leftbehind
leftbodies
leftovers
levelled | --seconds 60 --kill-by friend
levelled | --seconds 60 --kill-by host
lightqueue | | | risky
listshrink
loadreport
locks
lostfollower
lostgroup
lostwalk
mark
markcrash
mccarranroom
mismatch
nearbynumbers
neckstretch
nobody
nocell
npccopy
npcgap
officers
onlookers
orris
outofstep
owneffects
paladins
patrolgone | --seconds 60
phantom
progress
purgeclash
putback
questitem
questtalk
queueloop
rangerradio
regard
reloads
repeats
roomfight
scriptkill
scriptload | --seconds 200
secondarea | | | risky
secondbox
secondfight
secondlong | --seconds 1200 | --seconds 300
secondmemory
secondplaces | --places north,mormon,tent,gomorrah
secondplaces | --places boulder,mccarran,northvegas
secondplaces | --places villa,westtown,zion,bigmt
secondplaces | --places hopeville,divide
secondsave
secondspots | --places north,mormon
secondspots | --places boulder,mccarran
secondspots | --places villa,zion
secondspots | --places bigmt,divide
secondtalk
secondvisit | --seconds 600 | --seconds 180
shortfollow
silverrush
shopstock
soak | --seconds 900 | --seconds 300 | risky
stairs
stairspair
stairsplay
stealthsuit
surgery
swimmers
talkbring
texturetable
tops
topsfloorlate
ultraluxe
video | | | here
videotextures
vulpes
weaponclash | | | risky
"""
RISKY_WHY = ("Ten runs: a save load, far cells, or two game threads at once. There the rare crashes of December came from, "
             "and each would end a session.")
LEFT_OUT = {
    "alttab": "takes the whole screen, so only when the person at the PC says yes",
    "breaker": "its own part, by hours",
    "itemloadold": "itemload as before the fix, meant to fail",
    "topsfloor": "a replay of one scene seen once, to find its cause",
    "topsfloorcold": "the same with the casino read from disk each time",
    "farlimit": "in the part from the real save: only there does the host come near the limit as in play",
    "otherground": "in the part from the real save: with the lab's save nobody stands where they would be lifted",
}
EXPECTED = {"mismatch": r"\d+ differences lasted"}   # a run that has to fail like this

# decided on 2026-12-23: these are counted and reported, and don't start the Breaker's hours again unless one becomes frequent
ACCEPTED = {"+8FE046": "physics contacts", "+8FE112": "physics contacts", "+992745": "physics contacts: likely, not proven",
            "RealTimeMenus.dll+2C27": "moved in the middle of a talk"}
# all physics contact crashes are counted together, by address or by the call chain: a body's contacts let go (hkpWorldAgentUtil::removeAgent)
CONTACTS = {"+8FE046", "+8FE112", "+992745"}
REMOVE_AGENT = range(0x8C10B0, 0x8C1200)
RESTARTS = {"+4C6862": "a creature loaded from the save", "+422B4C": "an NPC loaded from the save"}   # even one of these does

HEAP = ("idle --seconds 60;far --seconds 90;fargrid --seconds 90;farinterior --seconds 90;fartight --seconds 120 --host-moves;"
        "followload --seconds 200;cellclash --seconds 90;gridpush --seconds 90;farplanes;farreload;arrivebeside;secondarea;"
        "copychurn --seconds 180;items;locks;dialogue;soak --seconds 300")
SAVE = ("idle --seconds 60;far --seconds 90;fargrid --seconds 90;farinterior --seconds 90;followload --seconds 200;secondarea;"
        "soak --seconds 300;farlimit;otherground;secondlong --seconds 1200")
BREAKER = [   # hours of play, groups ("" = the runner's own mix)
    (8, ""), (4, "travel=8,fight=6,bodies=6,saves=2,tight=1,areas=3,apart=2"),
    (4, "travel=6,fight=4,bodies=4,saves=2,tight=1,zion=8,apart=2")]
# the short round, for a day with little time: the most important first, cut off when the time is over
SHORT_HEAP = "far --seconds 90;followload --seconds 200;secondarea;fartight --seconds 120 --host-moves;farinterior --seconds 90;soak --seconds 300"
SHORT_SAVE = "far --seconds 90;followload --seconds 200;secondarea;farinterior --seconds 90;soak --seconds 300;farlimit;otherground"
SHORT_BREAKER = 6   # batches of the ordinary mix that come early; more fill the time at the end
# what people do in every session comes before what they rarely meet, and that before checks of the lab's own tools
SHORT_EARLY = ("idle items locks dialogue companion progress downed levelled fightrevive deadhere scriptkill hostdeaths questtalk questitem "
               "friendprogress bodyguard talkbring idlepair farinterior farground damfloor farbody friendstays companionsfollow onlyhere edgecopies copydoor leftcopies npccopy npcgap leavecopies bodydrag itemmoves secondfight secondtalk "
               "gatebattle regard caught hiddenkill canteen stealthsuit doctor instep putback swimmers scriptload copyhealth phantom aggro").split()
SHORT_LATE = ("crashlog loadreport errorbox mark markcrash mismatch video videotextures devicelost farmem secondmemory copyrace nocell freeditem freeduser leftbodies nobody damledge "
              "deadgroup gonegroup lostgroup lostwalk lostfollower latehelmet purgeclash bufferfail patrolgone secondvisit secondlong "
              "neckstretch fellout paladins doorahead outofstep floormany floorclip healthbar stairs stairspair stairsplay repeats bodyswap").split()

# the very first: that the games start and join, and what the last fixes went in for
SHORT_FIRST = {("idle", "--seconds 60"), ("halfloaded", ""), ("farinterior", "--seconds 90"),
               ("secondplaces", "--places villa,westtown,zion,bigmt"), ("friendprogress", "")}

FIRST_SEED = 100000   # no earlier run came near it


def plan_rows():
    """(scenario, options, options of the dry round, marks) of each line of PLAN."""
    rows = []
    for line in PLAN.strip().splitlines():
        cols = [c.strip() for c in line.split("|")] + [""] * 3
        rows.append((cols[0], cols[1], cols[2] or cols[1], cols[3].split()))
    return rows


def cut(runs, minutes):
    """How many runs in each batch of a scenario."""
    size = max(1, min(BATCH_RUNS, int(BATCH_MINUTES // max(minutes, 0.1))))
    return [min(size, runs - i) for i in range(0, runs, size)]


def make_jobs(round_, minutes, parts=("scenarios", "heap", "save", "breaker"), seed=FIRST_SEED):
    """All batches of a round, the longest first. minutes: what one run takes, by "scenario options", else by scenario."""
    dry, jobs = round_ == "dry", []

    def add(part, scenario, options, runs, here):
        each = minutes.get(f"{scenario} {options}".strip(), minutes.get(scenario, UNKNOWN_MINUTES))
        first = 1
        for n in cut(runs, each):
            jobs.append({"part": part, "scenario": scenario, "options": options, "runs": n, "first": first,
                         "minutes": round(each * n, 1), "here": here})
            first += n

    if "scenarios" in parts:
        for scenario, full, short, marks in plan_rows():
            add("scenarios", scenario, short if dry else full, 1 if dry else RISKY_RUNS if "risky" in marks else RUNS,
                "here" in marks)
    for part, rows in (("heap", HEAP), ("save", SAVE)):
        if part in parts:
            for row in rows.split(";"):
                scenario, _, options = row.partition(" ")
                if dry and scenario == "secondlong":
                    options = "--seconds 300"
                add(part, scenario, options, 1 if dry else RUNS, True)
    if "breaker" in parts and not dry:
        for hours, groups in BREAKER:
            for i in range(round(hours * 60 / BREAKER_PLAY + 0.49)):
                options = f"--seed {seed} --seed-step 1 --budget-minutes {BREAKER_BATCH - 2} --physics-guard {'on' if i % 2 else 'off'}"
                jobs.append({"part": "breaker", "scenario": "breaker", "options": options + (f" --groups {groups}" if groups else ""),
                             "runs": 1, "first": 1, "minutes": BREAKER_BATCH, "here": False})
                seed += 100
    count = collections.Counter()
    for job in sorted(jobs, key=lambda j: -j["minutes"]):
        count[job["part"], job["scenario"]] += 1
        job["id"] = f"{job['part']}-{job['scenario']}-{count[job['part'], job['scenario']]}"
    jobs.sort(key=lambda j: -j["minutes"])
    if dry:   # first what a short round afterwards has no time for
        risky = {r[0] for r in plan_rows() if "risky" in r[3]}
        for job in jobs:
            job["tier"] = (4 if job["part"] != "scenarios" else 2 if job["scenario"] in SHORT_LATE else
                           3 if job["scenario"] in risky or job["scenario"] in SHORT_EARLY else 1)
        jobs.sort(key=lambda j: j["tier"])
    return jobs


def make_short(minutes, seed=FIRST_SEED):
    """The short round: tier 0 what a fix has just gone in for; 1 the risky ones, Heap Replacer, the real save and some Breaker; 2 what every session has; 3 the
    risky ones again; 4 the rest; 5 checks of single guards and of the tools; 6 Breaker for as long as there is time."""
    jobs = []

    def add(tier, part, scenario, options, here=False):
        each = minutes.get(f"{scenario} {options}".strip(), minutes.get(scenario, UNKNOWN_MINUTES))
        jobs.append({"tier": tier, "part": part, "scenario": scenario, "options": options, "runs": 1, "first": 1, "minutes": each,
                     "here": here, "repeat": part != "breaker"})

    rows = [(s, dry, marks) for s, _, dry, marks in plan_rows()]
    for part, short in (("heap", SHORT_HEAP), ("save", SHORT_SAVE)):
        for row in short.split(";"):
            add(1, part, *row.partition(" ")[::2], here=True)
    for scenario, options, marks in rows:
        late, risky = scenario in SHORT_LATE, "risky" in marks
        add(0 if (scenario, options) in SHORT_FIRST else 5 if late else 1 if risky else 2 if scenario in SHORT_EARLY else 4, "scenarios", scenario, options, "here" in marks)
        if risky and not late:
            add(3, "scenarios", scenario, options)
            jobs[-1]["first"] = 2
    for i in range(40):
        jobs.append({"tier": 1 if i < SHORT_BREAKER else 6, "part": "breaker", "scenario": "breaker", "runs": 1, "first": 1,
                     "options": f"--seed {seed + 100 * i} --seed-step 1 --budget-minutes {BREAKER_BATCH - 2} --physics-guard {'on' if i % 2 else 'off'}",
                     "minutes": BREAKER_BATCH, "here": False, "repeat": False})
    jobs.sort(key=lambda j: (j["tier"], -j["minutes"]))
    count = collections.Counter()
    for job in jobs:
        count[job["part"], job["scenario"]] += 1
        job["id"] = f"{job['part']}-{job['scenario']}-{count[job['part'], job['scenario']]}"
    return jobs


def next_job(jobs, here, room=None):
    """The next batch. room: the minutes until all must be over; what takes longer is left out.
    A short round goes by its tiers. A full one: the longest batch that is left. The other PC can't play all, so this one first takes what only it can play, once that
    is as long as what is left for both."""
    if room is not None:
        jobs = [j for j in jobs if j["minutes"] + 1 <= room]
    if any("tier" in j for j in jobs):
        return min((j for j in jobs if here or not j["here"]), key=lambda j: j["tier"], default=None)
    if not here:
        return next((j for j in jobs if not j["here"]), None)
    mine = [j for j in jobs if j["here"]]
    rest = [j for j in jobs if not j["here"]]
    if mine and (not rest or mine[0]["minutes"] >= rest[0]["minutes"] or
                 sum(j["minutes"] for j in mine) / 4 >= sum(j["minutes"] for j in jobs) / 6):
        return mine[0]
    return rest[0] if rest else None


def estimate(jobs, here=4, there=2, room=None):
    """Minutes until each pair is done when each takes the next batch as it comes free: [this PC's], [the other's]. With room
    (minutes), what wouldn't be over by then is left, and jobs keeps it."""
    ends, left = [[0.0, True] for _ in range(here)] + [[0.0, False] for _ in range(there)], jobs if room else list(jobs)
    while left:
        for slot in sorted(ends, key=lambda e: e[0]):
            job = next_job(left, slot[1], None if room is None else room - slot[0])
            if job:
                slot[0] += job["minutes"] + (0.5 if slot[1] else 1.5)
                left.remove(job)
                break
        else:
            break
    return [round(e) for e, h in ends if h], [round(e) for e, h in ends if not h]


def results_in(text):
    """The runs a batch's output tells of; a run tried again after a crash at the start counts once, as it ended."""
    runs = {}
    for line in text.splitlines():
        if line.startswith('{"run"'):
            try:
                r = json.loads(line)
            except ValueError:
                continue
            runs[r["run"]] = r
    return [runs[n] for n in sorted(runs)]


def is_done(text):
    return re.search(r"(?m)^\d+ of \d+ runs passed", text) is not None


def ok(run):
    want = EXPECTED.get(run["scenario"])
    if want and not run.get("real_folder_changes"):
        return re.search(want, run.get("failure") or "") is not None
    return run["passed"]


def crashes_of(run):
    """A game that closed with no crash report (a full stack leaves none) counts too."""
    found = run.get("crashed") or (run.get("breaker") or {}).get("crashes") or []
    if found or run.get("startup_crash"):
        return found
    return [{"at": "closed by itself", "who": who} for who in re.findall(r"\((host|friend)\) closed by itself", run.get("failure") or "")]


def crash_places(run):
    return [c["at"] for c in crashes_of(run)]


def is_contact(crash):
    stack = crash.get("stack") or []
    calls = re.findall(r"FalloutNV\.exe\+([0-9A-F]+)", stack if isinstance(stack, str) else " ".join(map(str, stack)))
    return crash["at"] in CONTACTS or crash["at"] != "froze" and any(int(c, 16) in REMOVE_AGENT for c in calls)


def played_hours(run):
    """The Breaker notes its minutes of play; of a scenario it is the whole run, the start of the games too."""
    return (run["breaker"]["minutes"] / 60) if run.get("breaker") else (run.get("seconds") or 0) / 3600


def contact_rates(runs):
    """The physics contact crashes per hour played, host and friend apart, over all runs and over the Breaker's alone."""
    out = []
    for name, mine in (("all runs", runs), ("Breaker alone", [r for r in runs if r.get("breaker")])):
        hours = sum(map(played_hours, mine))
        if hours:
            n = collections.Counter(c.get("who", "?") for r in mine for c in crashes_of(r) if is_contact(c))
            out.append(f"- {name}, {hours:.1f} hours: " + ", ".join(f"{who} {n[who]} ({n[who] / hours:.2f} an hour)"
                                                                     for who in ["host", "friend"] + sorted(set(n) - {"host", "friend"})))
    return out


def verdict(at, times):
    """What a crash that came this often means for the Breaker's hours."""
    if at in ACCEPTED:
        return f"accepted ({ACCEPTED[at]}), doesn't start the count again unless it becomes frequent"
    if at in RESTARTS:
        return f"STARTS THE COUNT AGAIN ({RESTARTS[at]})"
    return "STARTS THE COUNT AGAIN: it came back" if times > 1 else "once: starts the count again only if it is our mod's fault"


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


# ---------------------------------------------------------------- a round's folder


class Round:
    def __init__(self, folder):
        self.folder = Path(folder)
        self.data = json.loads((self.folder / "round.json").read_text(encoding="utf-8"))
        self.config, self.jobs = self.data["config"], self.data["jobs"]
        self.out = self.folder / "out"
        self.stop, self.stop_now, self.not_here = self.folder / "stop", self.folder / "stop-now", self.folder / "stop-here"

    def state(self, job):
        """Where a batch stands: None, or what started.json says."""
        f = self.out / f"{job['id']}.json"
        return json.loads(f.read_text(encoding="utf-8")) if f.is_file() else None

    def note(self, job, **what):
        (self.out / f"{job['id']}.json").write_text(json.dumps({**(self.state(job) or {}), **what}), encoding="utf-8")

    def text(self, job):
        f = self.out / f"{job['id']}.txt"
        return f.read_text(encoding="utf-8", errors="replace") if f.is_file() else ""

    def table(self):
        rows, where, breaker, played, left = collections.OrderedDict(), collections.defaultdict(list), [], [], []
        for job in sorted(self.jobs, key=lambda j: (j["part"], j["scenario"], j["options"], j["first"])):
            s = self.state(job) or {}
            if s.get("state") not in ("done", "broken"):
                left.append(job)
                continue
            runs = results_in(self.text(job))
            options = re.sub(r"--(seed|seed-step|physics-guard) \S+ ?|--budget-minutes \d+ ?", "", job["options"]).strip()
            row = rows.setdefault((job["part"], job["scenario"], options), {"ok": 0, "n": 0, "s": 0, "bad": []})
            if s["state"] == "broken":
                row["n"] += job["runs"]
                row["bad"].append(f"{job['id']}: no result, see {self.out / job['id']}.txt")
            for r in runs:
                row["n"] += 1
                row["s"] += r.get("seconds") or 0
                row["ok"] += ok(r)
                played.append(r)
                pc = "" if s.get("pc") == "here" else f"{self.config['there']['name']}: "
                if r.get("breaker"):
                    breaker.append(r["breaker"])
                for at in crash_places(r):
                    if not ok(r):
                        where[at].append(f"{job['id']} run {r['run']}")
                if not ok(r):
                    why = r.get("failure") or ("passed, but had to fail" if r["passed"] else "real folders changed")
                    row["bad"].append(f"{pc}{r.get('folder', '?')}: {' '.join(crash_places(r))} {why[:200]}")
        out = [f"# Full test, {self.data['round']} round", "",
               f"Build `{self.data['dll_sha'][:8]}` ({Path(self.config['dll']).parent.name}), runner `{self.data['runner_sha'][:8]}`. "
               f"{len(self.jobs) - len(left)} of {len(self.jobs)} batches played, {round(sum(j['minutes'] for j in left))} minutes of play left.", "",
               "| Part | Scenario | Options | Passed | Minutes a run | Failed runs |", "|---|---|---|---|---|---|"]
        for (part, scenario, options), r in sorted(rows.items(), key=lambda kv: (not kv[1]["bad"], kv[0])):
            bad = "<br>".join(b.replace("|", "/") for b in r["bad"])
            out.append(f"| {part} | {scenario} | {options} | {r['ok']}/{r['n']} | {r['s'] / 60 / max(r['n'], 1):.1f} | {bad} |")
        out += ["", "## Crashes and freezes by place", ""]
        out += [f"- `{at}`: {len(runs)} times, {verdict(at, len(runs))}: {', '.join(runs)}" for at, runs in sorted(where.items(), key=lambda kv: -len(kv[1]))] or ["None."]
        out += ["", "Physics contact crashes together:", ""] + (contact_rates(played) or ["Nothing played yet."])
        if breaker:
            minutes, crashes = sum(b["minutes"] for b in breaker), sum(len(crashes_of(r)) for r in played if r.get("breaker"))
            out += ["", f"Breaker: {minutes / 60:.1f} hours of play, {crashes} crashes and freezes ({crashes / max(minutes / 60, 0.01):.2f} an hour), "
                        f"{sum(f.get('dead') == '1' for b in breaker for f in b['falls'])} dead bodies through the ground (accepted), "
                        f"{sum(f.get('dead') != '1' for b in breaker for f in b['falls'])} of the living (not accepted)."]
        return "\n".join(out) + "\n"


# ---------------------------------------------------------------- playing it


class Player:
    def __init__(self, round_, until=None, turns=False, first_on=""):
        self.r, self.c, self.until, self.turns, self.first_on = round_, round_.config, until, turns or bool(first_on), first_on
        self.most_here = len(first_on.split(",")) + 1 if first_on else 4   # one more waits, or someone else takes the pair between two
        self.running = {}   # job id -> (job, Popen or None)
        self.last_there, self.last_here, self.looked_there = 0.0, 0.0, 0.0
        import runner
        self.lab = runner

    def say(self, *words):
        print(time.strftime("%H:%M:%S"), *words, flush=True)

    def ssh(self, command, timeout=60):
        return subprocess.run(["ssh", "-o", "ConnectTimeout=15", self.c["there"]["name"], command], capture_output=True, text=True,
                              encoding="utf-8", errors="replace", timeout=timeout, stdin=subprocess.DEVNULL)

    def left(self):
        return [j for j in self.r.jobs if j["id"] not in self.running and (self.r.state(j) or {}).get("state") != "done"
                and (self.r.state(j) or {}).get("state") != "broken"]

    def end(self, job, text, stopped=False):
        """A batch has ended: its result counts, or it is played again (twice at most)."""
        self.running.pop(job["id"], None)
        s = self.r.state(job)
        if is_done(text) and not stopped:
            runs = results_in(text)
            self.r.note(job, state="done", ended=time.time())
            self.say(job["id"], f"{sum(map(ok, runs))} of {len(runs)} passed",
                     *[f"| {' '.join(crash_places(r))} {(r.get('failure') or '')[:160]}" for r in runs if not ok(r)])
            if job.get("repeat") and not all(map(ok, runs)):   # by chance or every time? the next pair that is free tells
                again = {**job, "id": job["id"] + "-again", "repeat": False, "tier": 1}
                self.r.jobs.append(again)
                self.r.data["jobs"] = self.r.jobs
                (self.r.folder / "round.json").write_text(json.dumps(self.r.data, indent=1), encoding="utf-8")
        elif stopped or s.get("tries", 1) < 3:
            self.r.note(job, state="again", tries=s.get("tries", 1) + (not stopped))
            self.say(job["id"], "is played again:", "stopped" if stopped else text[-200:].replace("\n", " "))
        else:
            self.r.note(job, state="broken")
            self.say(job["id"], "BROKEN, no result three times:", text[-300:].replace("\n", " "))
        (self.r.folder / "table.md").write_text(self.r.table(), encoding="utf-8")

    def options(self, job, here):
        args = shlex.split(job["options"]) + ["--keep-going"]
        if job["first"] != 1:
            args += ["--first-run", str(job["first"])]
        if job["part"] in ("heap", "save"):
            args += ["--overlay-host", self.c["heap"]]
        if job["part"] == "save":
            args += ["--save", self.c["save"]]
        if here:
            args += ["--stop-file", str(self.r.stop_now)]
        return args

    # this PC, through the queue

    def room(self):
        return None if self.until is None else (self.until - time.time()) / 60

    def may_play_here(self):
        if self.r.not_here.exists() or self.r.stop_now.exists() or not Path(self.c["here"]["allowed_while"]).is_file():
            return False
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq FalloutNV.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
        images = [self.lab.process_image(int(m)) for m in re.findall(r'"FalloutNV\.exe","(\d+)"', out)]
        root = str(Path(self.c["here"]["root"])).lower()
        return all(i and i.lower().startswith(root) for i in images)   # someone plays the real game: nothing more begins

    def start_here(self):
        if time.time() - self.last_here < 20 or sum(1 for j, _ in self.running.values() if self.r.state(j)["pc"] == "here") >= self.most_here:
            return
        self.last_here = time.time()
        queue = subprocess.run([sys.executable, self.c["here"]["queue"], "--list"], capture_output=True, text=True).stdout
        free = re.search(r"(?m)^pair \d: free$", queue) and not re.search(r"(?m)^waiting", queue)
        if not (free or self.turns) or not self.may_play_here():
            return
        job = next_job(self.left(), True, self.room())
        if not job:
            return
        command = [sys.executable, self.c["here"]["queue"], *(["--pairs", self.first_on, "--first"] if self.first_on else []), f"full test {job['id']} ({job['minutes']:.0f} min)", "--",
                   sys.executable, "-I", "-u", str(self.r.folder / "tools" / "lab" / "runner.py"), "--root", self.c["here"]["root"],
                   "--pair", "{pair}", "--backup", self.c["here"]["backup"], "--scenario", job["scenario"], "--runs", str(job["runs"]),
                   "--dll", self.c["dll"], *self.options(job, True)]
        with open(self.r.out / f"{job['id']}.txt", "w", encoding="utf-8") as f:
            p = subprocess.Popen(command, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                 creationflags=subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW)
        self.r.note(job, state="running", pc="here", pid=p.pid, started=time.time())
        self.running[job["id"]] = (job, p)
        self.say("begins here:", job["id"], job["options"])

    # the other PC

    def start_there(self):
        there = [j for j, _ in self.running.values() if self.r.state(j)["pc"] == "there"]
        own = self.c["there"].get("pair")   # one pair that is ours alone, the others' are left to them
        if len(there) >= (1 if own else self.c["there"]["pairs"]) or time.time() - self.last_there < (5 if own else 60):   # a gap, so that others get theirs first
            return
        self.last_there = time.time()
        job = next_job(self.left(), False, self.room())
        if not job:
            return
        t = self.c["there"]
        said = self.ssh(f"powershell -NoProfile -ExecutionPolicy Bypass -File {t['submit']} -Name full-{job['id']} -Pair {own or 0} -Dll {t['dll']} "
                        f"-Runner {t['runner']} -Scenario {job['scenario']} -Runs {job['runs']} "
                        f"-Extra \"{' '.join(self.options(job, False))}\"").stdout.strip()
        m = re.search(r"started on pair (\d): (\S+\.txt)", said)
        if m:
            self.r.note(job, state="running", pc="there", out=m[2], started=time.time())
            self.running[job["id"]] = (job, None)
            self.say(f"begins on {t['name']}, pair {m[1]}:", job["id"], job["options"])
        elif not said.startswith(("busy", "on hold")):
            self.say(f"{t['name']} said:", said[:300])

    def look(self):
        for job, p in list(self.running.values()):
            s = self.r.state(job)
            if s["pc"] == "here":
                if p.poll() is not None if p else not self.lab.alive(s["pid"]):
                    self.end(job, self.r.text(job), stopped=self.r.stop_now.exists())
            elif time.time() - self.looked_there > 30:
                text = self.ssh(f"type {s['out']}").stdout
                if re.search(r"(?m)^runner exit", text):
                    (self.r.out / f"{job['id']}.txt").write_text(text, encoding="utf-8")
                    self.last_there = time.time()
                    self.end(job, text)
                elif time.time() - s["started"] > 3 * 3600:
                    self.end(job, "")
        if time.time() - self.looked_there > 30:
            self.looked_there = time.time()

    def play(self):
        for job in self.r.jobs:   # what an earlier start of this script left running
            if (self.r.state(job) or {}).get("state") == "running":
                self.running[job["id"]] = (job, None)
        while self.running or (self.left() and not self.r.stop.exists() and (self.room() is None or self.room() > 0)):
            try:
                self.look()
                if not self.r.stop.exists():
                    self.start_here()
                    self.start_there()
            except (OSError, subprocess.SubprocessError) as e:   # the other PC doesn't answer: try again
                self.say("again after:", repr(e)[:200])
            time.sleep(3)
        self.say("stopped, more is left" if self.left() else "all played")
        print(self.r.table())


def end_games_here(round_):
    """The games of our own batches on this PC, by the pair each batch says it has."""
    import runner
    for job in round_.jobs:
        s = round_.state(job) or {}
        if s.get("state") != "running" or s.get("pc") != "here" or not runner.alive(s["pid"]):
            continue
        m = re.search(r"(?m)^pair (\d) for ", round_.text(job))
        if not m:
            runner.terminate(s["pid"])   # still in the queue
            continue
        root = runner.pair_root(Path(round_.config["here"]["root"]), int(m[1]))
        for pid in runner.game_pids_in(root / "game-a") + runner.game_pids_in(root / "game-b"):
            runner.terminate(pid)
        print(f"ended the games of {job['id']} on pair {m[1]}")


def prepare(args):
    config = json.loads(Path(args.config).read_text(encoding="utf-8"))
    folder, tools = Path(args.state), Path(__file__).resolve().parent.parent
    if (folder / "round.json").exists():
        sys.exit(f"{folder} already has a round; take another folder")
    (folder / "out").mkdir(parents=True)
    (folder / "tools" / "lab").mkdir(parents=True)
    for f in ("lab/runner.py", "lab/full_test.py", "timeline.py", "hangdump.ps1"):
        shutil.copy2(tools / f, folder / "tools" / f)
    minutes = json.loads(Path(args.minutes).read_text(encoding="utf-8")) if args.minutes else {}
    jobs = make_short(minutes, args.seed) if args.round == "short" else make_jobs(args.round, minutes, args.parts.split(","), args.seed)
    if args.only:
        jobs = [j for j in jobs if j["scenario"] in args.only.split(",")]
    data = {"round": args.round, "config": config, "dll_sha": sha(config["dll"]), "runner_sha": sha(folder / "tools/lab/runner.py"), "jobs": jobs}
    (folder / "round.json").write_text(json.dumps(data, indent=1), encoding="utf-8")
    if args.room:
        left = list(jobs)
        estimate(left, room=args.room)
        print(f"in {args.room} minutes: {len(jobs) - len(left)} batches, tiers", dict(collections.Counter(j.get("tier") for j in jobs if j not in left)),
              "; not played, without the last tier:", " ".join(j["id"] for j in left if j.get("tier") != 6))
        return
    here, there = estimate(jobs)
    print(f"{len(jobs)} batches, {sum(j['minutes'] for j in jobs) / 60:.1f} hours of games; ends after {max(here + there) / 60:.1f} hours: "
          f"this PC's pairs {here}, the other's {there} minutes")
    for part in ("scenarios", "heap", "save", "breaker"):
        print(f"  {part}: {sum(j['part'] == part for j in jobs)} batches, {sum(j['runs'] for j in jobs if j['part'] == part)} runs, "
              f"{sum(j['minutes'] for j in jobs if j['part'] == part) / 60:.1f} hours")


def to_the_other_pc(round_):
    """The build and the runner there are the same as here, or nothing starts."""
    t = round_.config["there"]
    lab = str(Path(t["runner"]).parent)
    there = lambda command: subprocess.run(["ssh", t["name"], command], capture_output=True, text=True, stdin=subprocess.DEVNULL).stdout
    there(f"cmd /c mkdir {lab} {Path(t['dll']).parent}")
    for a, b in ((round_.config["dll"], t["dll"]), (round_.folder / "tools/lab/runner.py", t["runner"]),
                 (round_.folder / "tools/timeline.py", str(Path(lab).parent / "timeline.py")),
                 (round_.folder / "tools/hangdump.ps1", str(Path(lab).parent / "hangdump.ps1"))):
        want = sha(a)
        if want not in there(f"certutil -hashfile {b} SHA256").replace(" ", ""):
            subprocess.run(["scp", "-q", str(a), f"{t['name']}:{b.replace(chr(92), '/')}"], check=True)
            if want not in there(f"certutil -hashfile {b} SHA256").replace(" ", ""):
                sys.exit(f"{b} on {t['name']} isn't the same as here")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("what", choices=("prepare", "run", "stop", "resume", "table"))
    p.add_argument("--state", required=True, help="the round's folder")
    p.add_argument("--config")
    p.add_argument("--round", choices=("full", "dry", "short"), default="full")
    p.add_argument("--room", type=float, help="prepare: also say what these minutes are enough for")
    p.add_argument("--until", help="run: HH:MM today, when all must be over")
    p.add_argument("--turns", action="store_true", help="run: wait for pairs in the queue, not only take those nobody wants")
    p.add_argument("--first-on", default="", help="run: before everyone else in the queue, on these pairs only (4, or 3,4). Only "
                   "when whoever shares out the pairs has said so")
    p.add_argument("--here", action="store_true", help="stop: only on this PC")
    p.add_argument("--parts", default="scenarios,heap,save,breaker")
    p.add_argument("--only", default="", help="only these scenarios, with commas between")
    p.add_argument("--minutes", help="a JSON file with the minutes one run of each scenario takes")
    p.add_argument("--seed", type=int, default=FIRST_SEED)
    p.add_argument("--now", action="store_true")
    args = p.parse_args()
    if args.what == "prepare":
        return prepare(args)
    sys.path.insert(0, str(Path(args.state) / "tools" / "lab"))
    r = Round(args.state)
    if args.what == "table":
        return print(r.table())
    if args.what == "resume":
        r.not_here.unlink(missing_ok=True)
        return r.stop_now.unlink(missing_ok=True)
    if args.what == "stop":
        (r.not_here if args.here else r.stop).touch()
        if args.now:
            r.stop_now.touch()
            end_games_here(r)
        return None
    if sha(r.config["dll"]) != r.data["dll_sha"] or sha(r.folder / "tools/lab/runner.py") != r.data["runner_sha"]:
        sys.exit("the build or the runner isn't the one this round began with")
    r.stop.unlink(missing_ok=True)
    r.stop_now.unlink(missing_ok=True)
    to_the_other_pc(r)
    until = time.mktime(time.strptime(time.strftime("%Y-%m-%d ") + args.until, "%Y-%m-%d %H:%M")) if args.until else None
    return Player(r, until, args.turns, args.first_on).play()


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
