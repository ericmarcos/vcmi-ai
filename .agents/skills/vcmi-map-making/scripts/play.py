"""Lets the built-in AI play a finished map many times without a window and compares the seats:
play.py <map.vmap> [games] [days] [side by side] [seconds per game]"""
import collections, json, os, random, shutil, statistics, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from kit import BIN, REPO, environment, home

path = Path(sys.argv[1]).resolve()
games, days, jobs, limit = ([int(v) for v in sys.argv[2:]] + [18, 21, max(1, (os.cpu_count() or 2) * 3 // 4), 110][len(sys.argv) - 2:])[:4]
work = path.parent / ".work" / f"play {path.stem}"
if work.exists():
    shutil.rmtree(work)                       # only results of earlier runs of this script
fixed = ["--no-starting-bonus"] if "no-starting-bonus" in (REPO / "clientapp/EntryPoint.cpp").read_text() else []


def play(seed):
    folder = work / str(seed)
    shutil.copy(path, home(folder) / "Maps" / path.name)
    with (folder / "out.txt").open("w") as out:
        try:
            code = subprocess.run([BIN / "vcmiclient", "--headless", "--testmap", f"Maps/{path.stem}", "--game-seed", str(seed), "--max-days", str(days),
                                   "--results", folder / "results.json", *fixed], cwd=BIN, env=environment(folder), stdout=out, stderr=out, timeout=limit).returncode
        except subprocess.TimeoutExpired:
            code = "too slow"
    return seed, code, json.loads((folder / "results.json").read_text()) if (folder / "results.json").exists() else None


first = random.randrange(10 ** 6)
with ThreadPoolExecutor(jobs) as pool:
    rows = list(pool.map(play, range(first, first + games)))
failed = [(seed, code) for seed, code, r in rows if code or not r]
if failed:
    print("did not finish:", failed, "see out.txt in", work)
marks = [d for d in (7, 14, 21, 28, 42, 56, 84) if d <= days]          # the days for which the game writes down strengths
power, lost, won = collections.defaultdict(lambda: collections.defaultdict(list)), collections.Counter(), collections.Counter()
for _, _, r in rows:
    for p in (r or {}).get("players", []):
        lost[p["color"]] += p["outcome"] == "lost"
        won[p["color"]] += p["outcome"] == "won"
        for day in [d for d in marks if d <= r["day"]]:                # a game that ended earlier says nothing about later days
            power[p["color"]][day].append(p["strength_by_day"].get(str(day), {}).get("army_strength", 0))
print(games - len(failed), "games of at most", days, "days; average army strength, and how far chance moves it")
for who in dict.fromkeys(p["color"] for _, _, r in rows if r for p in r["players"]):
    by = power[who]
    print(f"  {who:7}", "  ".join(f"day {d}: {statistics.mean(v):6.0f} ±{statistics.stdev(v) / len(v) ** .5 if len(v) > 1 else 0:5.0f}" for d, v in by.items()), f"  won {won[who]} lost {lost[who]}")
ends = sorted(r["day"] for _, _, r in rows if r and any(p["outcome"] == "won" for p in r["players"]))
print(len(ends), "games were won" + (f", on days {ends}" if ends else "") + f"; {len(rows) - len(failed) - len(ends)} reached the last day")
