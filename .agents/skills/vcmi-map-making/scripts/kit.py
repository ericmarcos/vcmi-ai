"""Builds mapkit against the game's existing build and runs it."""
import json, os, re, shlex, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
BUILD = Path(os.environ.get("VCMI_BUILD") or REPO / "build").resolve()
BIN = BUILD / "bin"
CACHE = BUILD / "mapkit"                      # inside the build folder, which git ignores
DATA = Path(os.environ.get("VCMI_DATA") or (
    Path.home() / "Library/Application Support/vcmi" if sys.platform == "darwin"
    else Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "vcmi"))


def tool():
    """The path of mapkit, compiled again when it or the game changed."""
    if not (BUILD / "build.ninja").exists() or not (BIN / "vcmiclient").exists():
        sys.exit(f"No Ninja build of the game in {BUILD}. Build vcmiclient first (docs/developers), or point VCMI_BUILD at a build.")
    if not (DATA / "Data").exists():
        sys.exit(f"No Heroes III data in {DATA}. Point VCMI_DATA at the folder that holds Data.")
    CACHE.mkdir(exist_ok=True)
    out, source = CACHE / "mapkit", HERE / "mapkit.cpp"
    if out.exists() and all(p.stat().st_mtime < out.stat().st_mtime for p in (source, *BIN.glob("libvcmi.*"))):
        return out
    lines = subprocess.check_output(["ninja", "-C", str(BUILD), "-t", "commands", "vcmiclient"], text=True).splitlines()
    compile_ = next(l for l in lines if "EntryPoint.cpp.o -c" in l).split(" -Winvalid-pch")[0]
    key = "clientapp/CMakeFiles/vcmiclient.dir/EntryPoint.cpp.o -o bin/vcmiclient"
    if key not in lines[-1]:
        sys.exit("The link command of vcmiclient has another form than kit.py expects.")
    print("Building mapkit", flush=True)
    obj, new = CACHE / "mapkit.o", CACHE / "mapkit.new"
    subprocess.run([*shlex.split(compile_), "-O0", "-g0", "-fno-access-control", "-w", "-c", str(source), "-o", str(obj)], cwd=BUILD, check=True)
    subprocess.run(lines[-1].replace(key, shlex.join([str(obj), "-o", str(new)])), shell=True, cwd=BUILD, check=True, stderr=subprocess.DEVNULL)
    new.replace(out)
    for old in ("catalog.json", "values.json"):
        (CACHE / old).unlink(missing_ok=True)
    return out


def home(folder):
    """A home folder of its own, so that nothing touches the player's settings and saves. Returns its data folder."""
    user = folder / ("home/Library/Application Support/vcmi" if sys.platform == "darwin" else "home/.local/share/vcmi")
    (user / "Maps").mkdir(parents=True, exist_ok=True)
    for name in ("Data", "Mp3"):
        if (DATA / name).exists() and not (user / name).exists():
            (user / name).symlink_to(DATA / name, target_is_directory=True)
    return user


def environment(folder):
    home(folder)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("VCMI_", "XDG_"))}
    env.update(HOME=str(folder / "home"), SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", SDL_RENDER_DRIVER="software")
    return env


def kit(work, mode, *args):
    """Runs one mode of mapkit and returns what it printed."""
    work.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([CACHE / "mapkit", mode, work, *map(str, args)], cwd=BIN, env=environment(work), capture_output=True, text=True, errors="replace")
    text = r.stdout + r.stderr
    if r.returncode or "DONE" not in text:
        sys.exit(f"mapkit {mode} failed ({r.returncode})\n" + text[-3000:])
    return text


def tables():
    """Every object the game knows with its templates, and every creature with its strength."""
    tool()
    for name in ("catalog", "values"):
        if not (CACHE / f"{name}.json").exists():
            kit(CACHE / "work", name, CACHE / f"{name}.json")
    return tuple(json.loads((CACHE / f"{name}.json").read_text()) for name in ("catalog", "values"))


def complaints(log):
    """What the engine warned about. Its failed seeks are how it reads any zip archive."""
    for line in log.replace("\x1b[0m", "\n").splitlines():
        color = next((c for c in ("\x1b[1;31m", "\x1b[1;33m", "\x1b[0;33m") if c in line), None)
        if color and "seek failed" not in line and line.strip() != color:
            yield line.replace(color, "").strip()


def config(folder):
    """The entries of the game's own config files, which may hold comments."""
    out = {}
    for path in sorted((REPO / "config").glob(folder)):
        plain = re.sub(r'("(?:\\.|[^"\\])*")|//[^\n]*|/\*.*?\*/', lambda m: m.group(1) or "", path.read_text(), flags=re.S)
        out.update(json.loads(re.sub(r",(\s*[}\]])", r"\1", plain)))
    return out


if __name__ == "__main__":
    catalog, values = tables()
    short = lambda s: s.split(":")[-1]
    names = dict(dt="dirt", sa="sand", gr="grass", sn="snow", sw="swamp", rg="rough", sb="subterranean", lv="lava", wt="water")
    if len(sys.argv) < 2:
        sys.exit("python kit.py objects [word] | creatures | dwellings [faction] | heroes [faction]")
    if sys.argv[1] == "objects":
        rows = {}
        for e in catalog:
            row = rows.setdefault(short(e["type"]), (set(), set()))
            row[0].add(short(e["subtype"])); row[1].update(names.get(t, t) for t in e.get("on", []))
        for kind, (subs, on) in sorted(rows.items()):
            word = sys.argv[2].lower() if len(sys.argv) > 2 else ""
            found = subs if word in kind.lower() else {s for s in subs if word in s.lower()}
            if found:
                print(f"{kind}: {' '.join(sorted(found))} | on {' '.join(sorted(on)) or 'any terrain'}")
    if sys.argv[1] == "creatures":
        for k, v in sorted(values.items(), key=lambda i: i[1]["value"]):
            if not v["special"]:
                print(short(k), "level", v["level"], "strength", v["value"])
    word = sys.argv[2].lower() if len(sys.argv) > 2 else ""
    if sys.argv[1] == "dwellings":
        creatures, rows = config("creatures/*.json"), []
        for name, d in config("objects/dwellings.json")["creatureGeneratorCommon"]["types"].items():
            c = creatures.get(short(d["creatures"][0][0]), {})
            rows.append((c.get("faction", "?"), c.get("level", 0), name, short(d["creatures"][0][0])))
        for faction, level, name, creature in sorted(rows):
            if word in faction:
                print(faction, "level", level, name, "->", creature)
    if sys.argv[1] == "heroes":
        for path in sorted((REPO / "config/heroes").glob(f"{word or '*'}.json")):
            for name, h in config(f"heroes/{path.name}").items():
                if "class" in h:
                    print(path.stem, h["class"], name, "|", ", ".join(f"{s['level']} {s['skill']}" for s in h.get("skills", [])), "|", json.dumps(h.get("specialty", {}))[:110])
