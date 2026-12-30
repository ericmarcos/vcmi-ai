"""Measures a built map as the engine loaded it, without trusting what craft.py meant to do: check.py <design.py>"""
import collections, heapq, json, sys
from pathlib import Path
from craft import COLORS, LOOSE
from terrain import AROUND, COST, ROAD_COST

path = Path(sys.argv[1]).resolve()
work = path.parent / ".work" / path.stem
engine, plan = (json.loads((work / f).read_text()) for f in ("engine.json", "plan.json"))
grid, N, PLAYERS = engine["grid"], plan["size"], plan["players"]
at = {(o["x"], o["y"], o["z"]): o for o in engine["objects"]}
guards = {p: o["strength"] for p, o in at.items() if o["type"] == "monster"}
start = {COLORS[o["owner"]]: (o["x"], o["y"], o["z"]) for o in engine["objects"] if o["type"] == "hero" and o["owner"] < len(COLORS)}
entered = lambda o: o and o["type"] not in LOOSE             # from below or from the side only
problems = []


def bad(*words):
    problems.append(words)
    print("PROBLEM:", *words)


def beside(p):
    return [(p[0] + i, p[1] + j, p[2]) for i, j in AROUND]


zone = collections.defaultdict(int)                          # the strongest monster touching each tile
for p, n in guards.items():
    for q in (p, *beside(p)):
        zone[q] = max(zone[q], n)


def steps(p, first):
    """Where a hero can go from a tile, with the movement points."""
    x, y, z = p
    here = at.get(p)
    if here and here["type"] == "subterraneanGate" and len(grid) > 1:
        yield (x, y, 1 - z), 0
    elif entered(here) and not first:
        return
    cost = ROAD_COST.get(plan["roads"][z][y][x]) or COST.get(plan["ground"][z][y][x], 100)
    for q in beside(p):
        if 0 <= q[0] < N and 0 <= q[1] < N and grid[z][q[1]][q[0]] not in "X~":
            if not (entered(at.get(q)) and q[1] > y or entered(here) and q[1] < y):
                yield q, cost * (1.4142 if q[0] != x and q[1] != y else 1)


def walk(p, more):
    """Spreads from a tile; more(so far, cost, tile) gives the new total, or None where a hero does not go."""
    best, queue = {p: 0}, [(0, p)]
    while queue:
        n, q = heapq.heappop(queue)
        if n > best[q]:
            continue
        for r, c in steps(q, q == p):
            m = more(n, c, r)
            if m is not None and m < best.get(r, 1e9):
                best[r] = m
                heapq.heappush(queue, (m, r))
    return best


picked = lambda q: q in at and at[q]["blocks"] and at[q]["type"] not in ("monster", "hero", "town")     # the engine visits these from the next tile
far = {w: walk(p, lambda n, c, q: n + c) for w, p in start.items()}
# the weakest army that gets there: a thing that is picked up is taken from the tile beside it, so its own tile does not count
hard = {w: walk(p, lambda n, c, q: n if picked(q) else max(n, zone[q])) for w, p in start.items()}
safe = {w: walk(p, lambda n, c, q: n + c if not zone[q] or picked(q) else None) for w, p in start.items()}

for w in PLAYERS:
    if w not in start:
        bad("no hero for", w)
    lost = [f"{o['what']} {p}" for p, o in at.items() if p not in far[w]]
    if lost:
        bad(w, "cannot reach", lost)
    others = [o for o in PLAYERS if o != w and start[o] in safe[w]]
    if others:
        bad(w, "can walk to", others, "without a fight")

print("\nThe same thing of every player, where the distances differ by more than 450 movement points:")
gaps, total = [], collections.Counter()
for s in plan["placed"]:
    spots = {w: tuple(p) for w, p in s["spots"].items()}
    what = f"{s['part']}: {s['kind']} {s['sub'] or ''}"
    if set(spots) != set(PLAYERS):
        bad(what, "is missing for", sorted(set(PLAYERS) - set(spots)))
    gone = [f"{w} {p}" for w, p in spots.items() if p not in at]
    if gone:
        bad(what, "is not where it should be:", gone)
        continue
    n = {w: far[w].get(p, 1e9) for w, p in spots.items()}
    gaps.append(max(n.values()) - min(n.values()))
    total.update(n)
    if gaps[-1] > 450:
        print("  ", what, {w: round(v) for w, v in n.items()})
    held = {w: zone[p] for w, p in spots.items()}
    if s["guard"]:
        if min(held.values()) < s["guard"] * .8:
            bad(what, "lacks its guard:", held)
        elif max(held.values()) > min(held.values()) * 1.25:
            print("   guards differ:", what, held)
if gaps:
    print(f"{len(gaps)} things per player; gap {sum(gaps) / len(gaps):.0f} on average, {max(gaps):.0f} at most. A day is about 1,500.")
    print("average distance to one's own things:", {w: round(total[w] / len(gaps)) for w in PLAYERS})

print("\nThings for all, distance and the strongest fight that cannot be avoided:")
for name, s in plan["middle"].items():
    p = tuple(s["at"])
    n, h = ({w: round(v[w].get(p, 1e9)) for w in PLAYERS} for v in (far, hard))
    own = max(at.get(q, {}).get("strength", 0) for q in (p, (p[0], p[1] - 1, p[2])) if q not in guards)
    print(f"   {name}: {n} fights {h}" + (f" and then its own army of {own}" if own else ""))
    if max(h.values()) > min(h.values()) * 1.25:
        bad(name, "takes a stronger army from some players than from others")

print("\nPrizes:")
reached = set().union(*far.values())
owned = {tuple(p): s["guard"] for s in plan["placed"] for p in s["spots"].values()} | {tuple(s["at"]): s["guard"] for s in plan["middle"].values()}
closed = 0
for p, o in at.items():
    if picked(p) and (owned.get(p) or o["type"] in ("pandoraBox", "artifact") and any(q in guards for q in beside(p))):
        ends = [q[:2] for q in beside(p) if q in reached and q not in guards and not zone[q]]
        closed += not ends
        if ends:
            bad(o["what"], p, "can be taken past its guard from", ends)
print("  ", closed, "guarded prizes can only be taken after a fight")
loose = [f"{o['what']} {p}" for p, o in at.items() if o["type"] in ("pandoraBox", "artifact", "libraryOfEnlightenment", "hillFort", "arena") and not zone[p] and not any(zone[q] for q in beside(p))]
if loose:
    print("   without a guard of their own, is that meant?", loose)

for w in PLAYERS:
    basic = [(o["subtype"], round(far[w][p])) for p, o in at.items() if o["type"] == "mine" and o["subtype"] in ("sawmill", "orePit") and safe[w].get(p, 1e9) < 1200]
    print(f"{w}: {len(safe[w])} tiles before the first fight; basic mines free to take: {basic}")
    if len({b[0] for b in basic}) < 2:
        bad(w, "has no free sawmill and ore pit within 1,200 movement points")

print("\nEmptiest spots, in steps to the nearest thing, wall or road:")
for z, rows in enumerate(grid):
    best = {(x, y): 0 for y in range(N) for x in range(N) if rows[y][x] != "." or plan["roads"][z][y][x]}
    todo = collections.deque(best)
    while todo:
        x, y = todo.popleft()
        for i, j in AROUND:
            q = (x + i, y + j)
            if 0 <= q[0] < N and 0 <= q[1] < N and q not in best:
                best[q] = best[x, y] + 1
                todo.append(q)
    print("   level", z, [(p, n) for p, n in sorted(best.items(), key=lambda i: -i[1])[:3]])

print("\nWhat a player cannot see from outside, to compare:")
seen = collections.defaultdict(collections.Counter)
for o in engine["objects"]:
    if o["type"] in ("town", "hero", "pandoraBox", "creatureBank", "dragonUtopia", "crypt") or "shrine" in o["type"]:
        seen[o["what"]][o["inside"].strip()] += 1
for what, rows in seen.items():
    print("  ", what)
    for inside, n in rows.items():
        print("     ", n, "x", inside[:230])
print("\nNOT OK," if problems else "\nOK,", len(problems), "problems")
sys.exit(bool(problems))
