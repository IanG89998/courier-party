"""Make two test copies of Fallout: New Vegas for the co-op test runner.

Copy A is a full copy of a game folder; copy B hard-links copy A's big read-only files (archives, plugins, the
executable) and copies everything else, so it can't write into A. Each copy gets the mods from a Mod Organizer
profile merged into its Data folder, the lab build of NVCoop.dll, its own NVCoop.ini, its own Documents folder
(saves) and its own AppData folder (plugins.txt). Nothing is written to the source game, Mod Organizer, or the real
Documents / AppData.

    python -I setup_copies.py --root <test folder> --game "<Steam game folder>" --mo2 "<Mod Organizer folder>" \\
        --dll build-lab\\Release\\NVCoop.dll --save "<a .fos to start from>"

More pairs, so that several runners can test at once, are made from that first pair: each in root\pairN with its
own port, lab pipes, Documents and AppData folders (game files hard-linked from the first pair's copy A).

    python -I setup_copies.py --root <test folder> --pair 2
"""

import argparse
import os
import shutil
import sys
from pathlib import Path

COPIES = ("a", "b")
SKIP_NAMES = {"logs"}
SKIP_SUFFIXES = {".log", ".dmp", ".walk"}
LINK_MIN_BYTES = 8 * 1024 * 1024
LINK_SUFFIXES = {".bsa", ".esm", ".esp", ".exe", ".dll"}
SAVE_NAME = "nvtest-start"


def pair_settings(pair):
    """Port and lab pipe prefix for a pair; pair 1 keeps the names it always had."""
    return 27960 + 10 * (pair - 1), "NVCoopLab-" if pair == 1 else f"NVCoopLab-p{pair}-"


def ini_for(copy, root, mode, pair=1):
    other = {"a": "host", "b": "join"}[copy]
    port, pipe = pair_settings(pair)
    return "\r\n".join([
        "[Coop]",
        f"Mode={mode or other}",
        "Address=127.0.0.1",
        f"Port={port}",
        "LanCoop=1",
        "IpHosting=1",
        f"Name=Tester{copy.upper()}",
        "AllowSecondCopy=1",
        "LabChannel=1",
        f"LabPipe={pipe}{copy}",
        "TestWindow=1",
        "TestMute=1",
        "FocusInput=1",
        f"TestDocuments={root / ('docs-' + copy)}",
        f"TestAppData={root / ('appdata-' + copy)}",
        "AutoApproveJoins=1",
        "LogLevel=debug",
        "",
    ])


def skipped(path):
    return path.name in SKIP_NAMES or path.suffix.lower() in SKIP_SUFFIXES or path.name.startswith("NVCoop-crash")


def copy_tree(src, dst):
    for dirpath, dirnames, filenames in os.walk(src):
        dirnames[:] = [d for d in dirnames if d not in SKIP_NAMES]
        rel = Path(dirpath).relative_to(src)
        (dst / rel).mkdir(parents=True, exist_ok=True)
        for name in filenames:
            s = Path(dirpath) / name
            if skipped(s):
                continue
            d = dst / rel / name
            if not d.exists() or d.stat().st_size != s.stat().st_size:
                shutil.copy2(s, d)


def link_tree(src, dst):
    """B from A: hard links for big read-only files, real copies for the rest."""
    for dirpath, dirnames, filenames in os.walk(src):
        rel = Path(dirpath).relative_to(src)
        (dst / rel).mkdir(parents=True, exist_ok=True)
        for name in filenames:
            s = Path(dirpath) / name
            d = dst / rel / name
            if skipped(s) or d.exists():
                continue
            if s.suffix.lower() in LINK_SUFFIXES and s.stat().st_size >= LINK_MIN_BYTES:
                os.link(s, d)
            else:
                shutil.copy2(s, d)


def merge_mods(mo2, profile, data):
    mods = mo2 / "mods"
    order = [l.strip()[1:] for l in (mo2 / "profiles" / profile / "modlist.txt").read_text(encoding="utf-8").splitlines()
             if l.startswith("+")]
    # modlist.txt lists the winner first: copy from last to first so earlier ones overwrite
    for name in reversed(order):
        folder = mods / name
        if not folder.is_dir():
            sys.exit(f"mod folder missing: {folder}")
        for dirpath, _, filenames in os.walk(folder):
            rel = Path(dirpath).relative_to(folder)
            for f in filenames:
                if rel == Path(".") and f.lower() in ("meta.ini",):
                    continue
                (data / rel).mkdir(parents=True, exist_ok=True)
                shutil.copy2(Path(dirpath) / f, data / rel / f)
    return order


def copy_real_inis(docs):
    """The game reads Fallout.ini and FalloutPrefs.ini from Documents at start-up, which a test copy has as its own
    folder from plugin load: give it copies of the real ones (read only)."""
    import winreg
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                        r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as k:
        real = Path(os.path.expandvars(winreg.QueryValueEx(k, "Personal")[0])) / "My Games" / "FalloutNV"
    mine = docs / "My Games" / "FalloutNV"
    mine.mkdir(parents=True, exist_ok=True)
    for name in ("Fallout.ini", "FalloutPrefs.ini"):
        if not (real / name).exists():
            sys.exit(f"no {name} in {real}: start the game once normally first")
        shutil.copyfile(real / name, mine / name)   # contents only: the real file is not touched


def make_pair(root, pair):
    """Another pair from the first one: game files from the first pair's copy A, its Documents and AppData."""
    target = root / f"pair{pair}"
    if (target / "pair.lock").exists():
        sys.exit(f"{target} is in use (pair.lock)")
    for copy in COPIES:
        game = target / f"game-{copy}"
        link_tree(root / "game-a", game)
        plugin_dir = game / "Data" / "NVSE" / "Plugins"
        (plugin_dir / "NVCoopLinkedSaves.txt").unlink(missing_ok=True)
        dll = plugin_dir / "NVCoop.dll"
        dll.unlink(missing_ok=True)
        shutil.copy2(root / "game-a" / "Data" / "NVSE" / "Plugins" / "NVCoop.dll", dll)
        with open(plugin_dir / "NVCoop.ini", "w", encoding="utf-8", newline="") as f:
            f.write(ini_for(copy, target, None, pair))
        for kind in ("docs", "appdata"):
            copy_tree(root / f"{kind}-{copy}", target / f"{kind}-{copy}")
        copy_real_inis(target / f"docs-{copy}")
    port, pipe = pair_settings(pair)
    print(f"done: {target} (port {port}, pipes {pipe}a and {pipe}b)")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--root", type=Path, required=True)
    p.add_argument("--pair", type=int, default=1, help="2 or more: make another pair from the first one")
    p.add_argument("--game", type=Path)
    p.add_argument("--mo2", type=Path)
    p.add_argument("--profile", default="Default")
    p.add_argument("--dll", type=Path)
    p.add_argument("--save", type=Path)
    p.add_argument("--inis", action="store_true", help="only copy the real INIs into every pair's Documents folders")
    a = p.parse_args()
    if a.inis:
        root = a.root.resolve()
        for pair_root in [root] + sorted(root.glob("pair*")):
            if (pair_root / "game-a").is_dir():
                for copy in COPIES:
                    copy_real_inis(pair_root / f"docs-{copy}")
                print("INIs copied:", pair_root)
        return
    if a.pair > 1:
        return make_pair(a.root.resolve(), a.pair)
    if not (a.game and a.mo2 and a.dll and a.save):
        p.error("the first pair needs --game, --mo2, --dll and --save")

    root = a.root.resolve()
    for forbidden in (a.game.resolve(), a.mo2.resolve()):
        if root == forbidden or forbidden in root.parents or root in forbidden.parents:
            sys.exit(f"--root must be outside {forbidden}")
    game_a, game_b = root / "game-a", root / "game-b"
    print("copy A from", a.game)
    copy_tree(a.game, game_a)
    order = merge_mods(a.mo2, a.profile, game_a / "Data")
    print("mods merged:", ", ".join(order))
    print("copy B from A")
    link_tree(game_a, game_b)
    plugins = (a.mo2 / "profiles" / a.profile / "plugins.txt").read_text(encoding="utf-8")
    for copy in COPIES:
        game = root / f"game-{copy}"
        plugin_dir = game / "Data" / "NVSE" / "Plugins"
        dll = plugin_dir / "NVCoop.dll"
        if dll.exists():
            dll.unlink()   # B's may be a link to A's
        shutil.copy2(a.dll, dll)
        with open(plugin_dir / "NVCoop.ini", "w", encoding="utf-8", newline="") as f:
            f.write(ini_for(copy, root, None))
        for stale in ("NVCoopLinkedSaves.txt",):
            (plugin_dir / stale).unlink(missing_ok=True)
        appdata = root / f"appdata-{copy}" / "FalloutNV"
        appdata.mkdir(parents=True, exist_ok=True)
        (appdata / "plugins.txt").write_text(plugins, encoding="utf-8")
        saves = root / f"docs-{copy}" / "My Games" / "FalloutNV" / "Saves"
        saves.mkdir(parents=True, exist_ok=True)
        for suffix in (".fos", ".nvse"):
            src = a.save.with_suffix(suffix)
            if src.exists():
                shutil.copy2(src, saves / (SAVE_NAME + suffix))
        copy_real_inis(root / f"docs-{copy}")
        (game / "steam_appid.txt").write_text("22380", encoding="ascii")
    print("done:", root)


if __name__ == "__main__":
    main()
