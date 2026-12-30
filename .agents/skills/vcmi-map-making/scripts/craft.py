"""Makes a VCMI map from a design file. The design says what each area is and what stands in it; this finds the places.

  craft.py <design.py> search [seconds] [jobs]   try many lands and placings side by side, keep the most even one
  craft.py <design.py> build                     write the map and its pictures from the best one found
  craft.py <design.py> look <x> <y> <z> [size]   cut a piece out of the picture at full size
"""
import collections, heapq, importlib.util, itertools, json, os, random, shutil, subprocess, sys, time, zipfile
from pathlib import Path
from kit import complaints, kit, tables
from terrain import AROUND, COST, LETTER, Level, NoRoom, ROAD_COST, ROAD_LETTER, SIDE, noise

COLORS = ["red", "blue", "tan", "green", "orange", "purple", "teal", "pink"]
CODE = dict(d="dt", a="sa", g="gr", n="sn", s="sw", r="rg", u="sb", v="lv", w="wt")
CODE["#"] = "rc"
ROAD = dict(d="pd", g="pg", c="pc")
# Picked up or fought from the tile beside them; everything else is entered, from below or from the side
LOOSE = {"hero", "monster", "artifact", "resource", "treasureChest", "pandoraBox", "campfire", "sign", "scholar", "spellScroll", "prison",
         "randomArtifact", "randomArtifactTreasure", "randomArtifactMinor", "randomArtifactMajor", "randomArtifactRelic", "randomResource"}
SMALL = {"rock", "shrub", "stump", "flowers", "trees", "oakTrees", "pineTrees", "grassHills", "roughHills", "deadVegetation", "swampFoliage",
         "treesDUPLICATE", "mandrake", "subterraneanRocks", "mushrooms", "crater", "lavaFlow", "sandDune"}
CAVE = {"subterraneanRocks", "mushrooms", "crater", "lavaFlow", "sandDune"}
SCENERY = dict(M={"mountain", "grassHills", "roughHills", "dirtHills"} | CAVE,
               T={"pineTrees", "oakTrees", "trees", "treesDUPLICATE", "swampFoliage", "deadVegetation"} | CAVE,
               R={"rock", "shrub", "roughHills", "grassHills", "outcropping", "flowers", "stump", "mound", "cactus", "mandrake", "trees"} | CAVE)
FAR = 1e9
short = lambda s: s.split(":")[-1]
text = lambda s: dict(message=[0], exactStrings=[s])
game_text = lambda key: dict(message=[2], stringsTextID=[key])


# --- options of things, for a design

def chest(size):
    """0: 1,000 gold or 500 experience, 1: 1,500 or 1,000, 2: 2,000 or 1,500. Without it the game rolls."""
    return dict(rewardable=dict(preset={"dice@map": size}))


bank = chest          # the size of a creature bank, from 0 (weakest) up


def shrine(spell):
    return dict(rewardable=dict(preset={"spell@gainedSpell": "core:" + spell}))


def army(**stacks):
    return [dict(type="core:" + c, amount=n) for c, n in stacks.items()] + [{}] * (7 - len(stacks))


def footprint(mask):
    """Offsets from the anchor (bottom right) of the entrance, the blocked and the drawn cells."""
    entry, blocked, drawn = None, set(), set()
    for y, row in enumerate(mask):
        for x, ch in enumerate(row):
            at = (x - len(row) + 1, y - len(mask) + 1)
            if ch != "0":
                drawn.add(at)
            if ch in "BHAT":
                blocked.add(at)
            if ch in "AT":
                entry = at
    return entry, blocked, drawn


class Map:
    def __init__(self, design, state, fixes=({}, {})):
        self.d, self.n, self.state, self.fixes = design, design.SIZE, state, fixes
        self.players = list(design.PLAYERS)
        self.rng, self.dice = random.Random(state["seed"] * 7919 + 1), random.Random(state["salt"])
        self.catalog, self.values = CATALOG, {short(k): v for k, v in VALUES.items()}
        self.levels, self.objects, self.count, self.shapes = [], [], collections.Counter(), {}
        every = lambda: ([set(), set()])
        self.solids, self.clumps = [{}, {}], [{}, {}]                                  # tile -> what blocks it
        self.keeps, self.drawn, self.busy, self.sealed = every(), every(), every(), every()   # must stay free; under a picture; taken by a fight; closed for good
        self.crowd = [[[0] * self.n for _ in range(self.n)] for _ in (0, 1)]
        self.start, self.towns, self.stairs, self.each_, self.shared_, self.placed, self.middle = {}, {}, {}, [], [], [], {}
        self.gaps, self.misses, self.missing, self.grail_at, self.goals = [], [], [], None, {}
        self.pending, self.gaps_shared = [], []

    # --- what a design calls

    def land(self, areas, lakes=(), jitter=None):
        """areas: name -> (x, y, size, terrain). "red.home" belongs to red; a name without a player is shared ground."""
        by = self.n / 24 if jitter is None else jitter
        shift = self.state["shift"]
        self.areas = {}
        for k, (x, y, size, ground) in areas.items():
            a, b, c = shift.get(k, (0, 0, 1))
            self.areas[k] = (x + self.rng.uniform(-by, by) + a, y + self.rng.uniform(-by, by) + b, size * c, LETTER[ground])
        lv = Level(self.n, self.rng)
        lv.shape_surface(self.areas, lakes)
        self.levels = [lv]

    def town(self, player, faction, hero_class, hero, *, stacks=None, skills=None, primary=None, buildings=None, spells=None, name=None):
        """The starting town and hero of a player, near the middle of "<player>.home"."""
        lv, home = self.levels[0], player + ".home"
        ax, ay = lv.anchors[home]
        spots = sorted(((x - ax) ** 2 + (y - ay) ** 2 + self.rng.random() * 14, x, y) for x, y in self.tiles(home) if 5 <= x < self.n - 5 and 6 <= y < self.n - 5)
        for _, x, y in spots:
            room = [(x + i, y + j) for i in range(-3, 4) for j in range(-3, 3)]
            if all(lv.area[b][a] == home and lv.ground[b][a] != "w" for a, b in room):
                break
        else:
            raise NoRoom("no room for the town of " + player)
        for a, b in room:
            lv.open[b][a] = True
        self.towns[player] = (x, y)
        options = dict(owner=player, hasFort=True)
        if buildings:
            options["buildings"] = dict(allOf=list(buildings))
        if spells:
            options["obligatorySpells"] = ["core:" + s for s in spells]
        if name:
            options["name"] = name
        who = dict(owner=player, type="core:" + hero, experience=0)
        if stacks:
            who["army"] = army(**stacks)
        if skills:
            who["secondarySkills"] = [dict(skill="core:" + k, level=v) for k, v in skills.items()]
        if primary:
            who["primarySkills"] = primary
        self.start[player] = (x, y + 1, 0)
        lv.anchors[home] = (x, y + 1)
        self.pending += [("town", faction, x, y, options), ("hero", hero_class, x, y + 1, who)]

    def join(self, links, level=0):
        """links: (area, area, road or None, guard or None). Areas touch nowhere else. Call it once per level, after the towns."""
        lv = self.levels[level]
        shut = {(x + i, y + j) for x, y in self.towns.values() for i in range(-3, 4) for j in range(-4, 1)} if not level else \
               {(x + i, y + j) for x, y in self.stairs.values() for i in range(-2, 3) for j in range(-2, 1)}
        if not level:
            lv.separate()
            lv.mend(self.fixes[0])
        for a, b, road, _ in links:
            lv.link(a, b, ROAD_LETTER.get(road), shut)
        if level:
            lv.finish_caves()
            lv.mend(self.fixes[1])
        else:
            lv.separate(lv.ways)
            for x, y in self.towns.values():
                for i in (-1, 0, 1):
                    if any(road for _, _, road, _ in links):
                        lv.road.setdefault((x + i, y + 1), "c")
            for kind, sub, x, y, options in self.pending:
                if kind == "hero":
                    self.loose(kind, sub, x, y, 0, options)
                elif not self.fits(kind, sub, x, y, 0):
                    raise NoRoom("the town does not fit")
                else:
                    self.building(kind, sub, x, y, 0, options)
        for x, y in lv.cuts:
            self.busy[level].update((x + i, y + j) for i, j in itertools.product((-1, 0, 1), repeat=2))
        if level:
            for name, (x, y) in self.stairs.items():
                if not self.fits("subterraneanGate", "object", x, y, 1):
                    raise NoRoom("a gate does not fit below")
                self.building("subterraneanGate", "object", x, y, 1)
        for k, (a, b, _, foe) in enumerate(links):
            if foe:
                self.guard(foe, a, *lv.passes[a, b], level, turn=k)

    def caves(self, areas):
        """areas: name -> dict(under=<surface area>, at=<distance>, guard=..., r=..., ground=...) for a cave with a gate,
        or dict(x=, y=, r=, ground=) for one that is only joined to others."""
        spots, clear = {}, []
        gates = {k: v for k, v in areas.items() if "under" in v}
        far = self.distances()
        for k, (name, v) in enumerate(gates.items()):
            who = self.owner(v["under"])
            x, y = self.choose(v["under"], 0, "subterraneanGate", "object", self.goal(v["under"], v.get("at", "+0"), far), True, self.reach(far, who))
            self.building("subterraneanGate", "object", x, y, 0)
            if v.get("guard"):
                self.guard(v["guard"], name, x, y + 1, 0)
            else:
                self.busy[0].add((x, y + 1))
            self.stairs[name] = (x, y)
            clear.append((name, x, y))
        a, b = self.n / 9.6, self.state["shift"]
        for name, v in areas.items():
            x, y = self.stairs[name] if name in self.stairs else (v["x"], v["y"])
            i, j, c = b.get(name, (0, 0, 1)) if name not in self.stairs else (0, 0, 1)
            spots[name] = (x + i, y + j, v.get("r", a) * c * self.rng.uniform(.95, 1.05), LETTER[v.get("ground", "subterranean")])
        lv = Level(self.n, self.rng)
        lv.shape_caves(spots, clear)
        for name, (x, y) in self.stairs.items():
            if not lv.open[y + 2][x]:
                raise NoRoom("a gate is walled in")
            lv.anchors[name] = (x, y + 2)
        self.levels.append(lv)
        self.areas.update(spots)

    def each(self, part, kind, /, sub=None, at="gap", guard=None, options=None, **more):
        """The same thing in "<player>.<part>" of every player.
        at: movement points from the town; "+300" counts from where the area begins; "gap" is the emptiest spot, as far as for the others.
        guard: a strength, or (strength, creature, ...). sub and options can be dicts by player."""
        self.each_.append(dict(part=part, kind=kind, sub=sub, at=at, guard=guard, options={**(options or {}), **more} or None))

    def shared(self, name, area, kind, /, sub=None, guard=None, options=None, **more):
        """One thing for the whole map, as evenly far from all towns as the area allows."""
        self.shared_.append(dict(name=name, part=area, kind=kind, sub=sub, guard=guard, options={**(options or {}), **more} or None))

    def grail(self, area):
        """The Grail, on a tile of an area that can be dug. Place obelisks too, or nobody can find it."""
        self.grail_at = area

    # --- the ground

    def owner(self, area):
        who = area.split(".")[0]
        return who if who in self.players else None

    def level_of(self, area):
        for z, lv in enumerate(self.levels):
            if area in lv.anchors:
                return z
        raise SystemExit(f"The design has no area {area}")

    def tiles(self, area):
        lv = self.levels[self.level_of(area)]
        return [(x, y) for x, y in lv.tiles() if lv.area[y][x] == area and lv.ground[y][x] not in "w#"]

    def free(self, x, y, z):
        lv = self.levels[z]
        return lv.inside(x, y) and lv.open[y][x] and (x, y) not in self.solids[z] and lv.ground[y][x] not in "w#"

    def step(self, x, y, z):
        lv = self.levels[z]
        return ROAD_COST.get(lv.road.get((x, y))) or COST.get(lv.ground[y][x], 100)

    def distances(self):
        """Movement points from each town to every tile, as the map is now. Fights are not counted."""
        known, lanes = {}, [(i, j, 1.4142 if i and j else 1) for i, j in AROUND]
        free = [{p for p in lv.tiles() if self.free(*p, z)} for z, lv in enumerate(self.levels)]
        doors = {(x, y + 1) for x, y in self.stairs.values()} if len(self.levels) > 1 else ()

        def ways(p):
            if p not in known:
                x, y, z = p
                c, open_ = self.step(x, y, z), free[z]
                known[p] = [((x + i, y + j, z), c * k) for i, j, k in lanes if (x + i, y + j) in open_] + ([((x, y, 1 - z), 1)] if (x, y) in doors else [])
            return known[p]
        return {who: self.spread(p, ways) for who, p in self.start.items()}

    @staticmethod
    def spread(start, ways):
        best, queue = {start: 0}, [(0, start)]
        while queue:
            n, p = heapq.heappop(queue)
            if n > best[p]:
                continue
            for q, c in ways(p):
                if n + c < best.get(q, FAR):
                    best[q] = n + c
                    heapq.heappush(queue, (n + c, q))
        return best

    def reach(self, far, who):
        """The distances of one player, or for shared ground the average of all."""
        if who:
            return far[who]
        return {p: sum(far[w].get(p, FAR) for w in self.players) / len(self.players) for p in far[self.players[0]]}

    def goal(self, area, at, far):
        """The wanted distance: the same number for every player, also when it counts from the edge of the area."""
        if not isinstance(at, str):
            return at
        part = area.split(".", 1)[1] if self.owner(area) else None
        same = [f"{w}.{part}" for w in self.players] if part else [area]
        begins = []
        for a in same:
            z, dist = self.level_of(a), self.reach(far, self.owner(a))
            begins.append(min((dist.get((*p, z), FAR) for p in self.tiles(a)), default=FAR))
        return sum(begins) / len(begins) + int(at)

    # --- one thing

    def template(self, kind, sub, code):
        key = kind, sub, code
        if key not in self.shapes:
            fit = [e for e in self.catalog if short(e["type"]) == kind and (sub is None or short(e["subtype"]) == sub)]
            if not fit:
                raise SystemExit(f"The game has no {kind} {sub or ''}; see kit.py objects")
            native = [e for e in fit if code in e.get("on", [])]
            if not native and any(short(e["type"]) == kind + "DUPLICATE" for e in self.catalog):
                return self.template(kind + "DUPLICATE", sub, code)
            if not native and kind not in LOOSE | {"town"}:
                raise NoRoom(f"{kind} {sub} cannot stand on {next(k for k, v in LETTER.items() if CODE[v] == code)}")
            best = min(native or fit, key=lambda e: len(e.get("on", [])) or 99)        # the look made for the fewest terrains
            self.shapes[key] = short(best["type"]), short(best["subtype"]), best["template"]
        return self.shapes[key]

    def add(self, kind, sub, t, x, y, z, options=None):
        self.count[kind] += 1
        o = dict(type=kind, subtype=sub, instanceName=f"{kind}_{self.count[kind]}", x=x, y=y, l=z, template={k: v for k, v in t.items() if k != "allowedTerrains"})
        if options:
            o["options"] = options
        self.objects.append(o)
        return o

    def fits(self, kind, sub, x, y, z):
        """What a building with its entrance at x, y would cover, or None. The tile below the entrance must stay free."""
        lv = self.levels[z]
        if not lv.inside(x, y, 1) or lv.ground[y][x] in "w#" or (x, y) in self.sealed[z]:
            return None
        try:
            kind, sub, t = self.template(kind, sub, CODE[lv.ground[y][x]])
        except NoRoom:
            return None
        entry, blocked, drawn = footprint(t["mask"])
        if entry is None:
            raise SystemExit(f"{kind} {sub} has no entrance; it is scenery")
        ax, ay = x - entry[0], y - entry[1]
        body, seen = {(ax + i, ay + j) for i, j in blocked}, {(ax + i, ay + j) for i, j in drawn}
        if not self.free(x, y + 1, z) or not all(lv.inside(a, b, 1) for a, b in body) or not all(lv.inside(a, b) for a, b in seen):
            return None
        for a, b in body:
            if (a, b) in self.solids[z] or (a, b) in self.keeps[z] or (a, b) in lv.road or lv.ground[b][a] in "w#" or (a, b) in self.busy[z]:
                return None
        if any(lv.ground[b][a] == "w" for a, b in seen) or seen & self.keeps[z] or (x, y) in self.drawn[z]:
            return None
        return (kind, sub, t, ax, ay, body, seen) if self.whole(body, z, (x, y + 1)) else None

    def whole(self, body, z, start=None):
        """Whether the open tiles around a body stay joined to each other without it."""
        ring = {(a + i, b + j) for a, b in body for i, j in AROUND} - body
        ring = {p for p in ring if self.free(*p, z)}
        if not ring:
            return False
        todo = [start or min(ring)]
        found = set(todo)
        while todo:
            a, b = todo.pop()
            for i, j in AROUND:
                q = (a + i, b + j)
                if q in ring and q not in found:
                    found.add(q); todo.append(q)
        return found == ring

    def crowded(self, x, y, z):
        for i in range(-4, 5):
            for j in range(abs(i) - 4, 5 - abs(i)):
                if self.levels[z].inside(x + i, y + j):
                    self.crowd[z][y + j][x + i] += 1

    def building(self, kind, sub, x, y, z, options=None):
        found = self.fits(kind, sub, x, y, z)
        if not found:
            raise NoRoom(f"{kind} {sub} does not fit")
        kind, sub, t, ax, ay, body, seen = found
        self.solids[z].update(dict.fromkeys(body, f"{kind} {sub}"))
        self.keeps[z] |= {(x, y), (x, y + 1)}
        self.crowded(x, y, z); self.crowded(x, y + 1, z)
        self.drawn[z] |= seen - {(x, y)}
        self.add(kind, sub, t, ax, ay, z, options)

    def loose(self, kind, sub, x, y, z, options=None):
        """Something a hero picks up or fights; its tile stays free."""
        kind, sub, t = self.template(kind, sub, CODE[self.levels[z].ground[y][x]])
        entry, _, _ = footprint(t["mask"])
        self.keeps[z].add((x, y))
        self.crowded(x, y, z)
        self.add(kind, sub, t, x - entry[0], y - entry[1], z, options)

    def guard(self, foe, area, x, y, z, turn=0):
        """Monsters of a given strength. Every player gets the same strength; the creature can differ."""
        strength, *kinds = foe if isinstance(foe, (tuple, list)) else (foe,)
        if not kinds:
            kinds = sorted(k for k, v in self.values.items() if not v["special"] and 6 <= strength / max(v["value"], 1) <= 45)[::3] or \
                [min((k for k, v in self.values.items() if not v["special"]), key=lambda k: abs(strength / 5 - self.values[k]["value"]))]
        who = self.owner(area)
        kind = kinds[((self.players.index(who) if who else 0) + turn + int(strength) // 10) % len(kinds)]
        if kind not in self.values:
            raise SystemExit(f"The game has no creature {kind}; see kit.py creatures")
        self.loose("monster", kind, x, y, z, dict(amount=max(1, round(strength / self.values[kind]["value"])), character="hostile", neverFlees=True))
        self.busy[z].update((x + i, y + j) for i, j in itertools.product((-1, 0, 1), repeat=2))

    def seal(self, x, y, z, far):
        """Where the guard of a loose treasure stands and what must be closed, so that the guard stops a hero on every tile beside it.
        Taking a treasure from the next tile starts no fight unless that tile itself touches the guard."""
        near = [(x + i, y + j) for i, j in AROUND]
        stand = [p for p in near if self.free(*p, z) or p in self.keeps[z]]
        ways = []
        for a, b in stand:
            if not self.free(a, b, z) or (a, b) in self.keeps[z] | self.drawn[z] | self.busy[z] or (a, b, z) not in far:
                continue
            shut = {p for p in stand if max(abs(p[0] - a), abs(p[1] - b)) > 1}
            if shut & (self.keeps[z] | self.busy[z]) or any(p in self.levels[z].road for p in shut):
                continue
            if self.whole(shut | {(x, y)}, z, (a, b)):
                ways.append((far[a, b, z] + 60 * len(shut), (a, b), shut))
        return min(ways, default=None, key=lambda w: w[:2])

    def enclose(self, x, y, z, far):
        """Closes the far side of a treasure with trees or rocks and returns the place of its guard."""
        _, spot, shut = self.seal(x, y, z, far)
        for a, b in sorted(shut):
            self.levels[z].open[b][a] = False
            self.clumps[z][a, b] = self.dice.choice("RM" if self.levels[z].caves else "RT")
        self.sealed[z] |= {p for p in ((x + i, y + j) for i, j in AROUND) if not self.free(*p, z) and p not in self.keeps[z]}
        self.busy[z] |= self.sealed[z] | {(x, y)}
        return spot

    # --- finding places

    def choose(self, area, z, kind, sub, target, guarded, far):
        """The tile whose distance is closest to the target, a little off the crowd and against a wall."""
        lv, loose, choices = self.levels[z], kind in LOOSE, []
        for x, y in self.tiles(area):
            front = (x, y) if loose else (x, y + 1)
            n = far.get((*front, z))
            if n is None or front in self.keeps[z] or (x, y) in self.keeps[z] or (x, y) in lv.road:
                continue
            if kind == "subterraneanGate" and not lv.inside(x, y, 6):
                continue
            miss = abs(n - target) / 130
            miss += miss * miss * .25
            if guarded and any((front[0] + i, front[1] + j) in lv.road for i in range(-2, 3) for j in range(-2, 3)):
                continue
            walls = sum(not self.free(x + i, y + j, z) for i, j in AROUND)
            choices.append((miss + self.crowd[z][y][x] * .8 - walls * .16 + self.dice.random() * .9, x, y))
        for _, x, y in sorted(choices):
            if not loose:
                if self.fits(kind, sub, x, y, z):
                    return x, y
            elif self.free(x, y, z) and (x, y) not in self.busy[z] | self.drawn[z] and (self.seal(x, y, z, far) if guarded else self.whole({(x, y)}, z)):
                return x, y
        raise NoRoom(f"no place for {kind} {sub or ''} in {area}")

    def clearance(self, z):
        """Steps from every open tile to the nearest thing, wall or road."""
        lv = self.levels[z]
        best = {p: 0 for p in lv.tiles() if not self.free(*p, z) or p in self.keeps[z] or p in lv.road}
        todo = collections.deque(best)
        while todo:
            x, y = todo.popleft()
            for i, j in AROUND:
                q = (x + i, y + j)
                if lv.inside(*q) and q not in best:
                    best[q] = best[x, y] + 1
                    todo.append(q)
        return best

    def gap(self, area, z, kind, sub, others, far):
        """The emptiest place in an area, about as far from the town as the same thing of the other players."""
        room, choices = self.clearance(z), []
        for x, y in self.tiles(area):
            n = far.get((x, y + 1, z))
            if n is not None and (x, y + 1) not in self.keeps[z] | self.busy[z] and (x, y + 1) not in self.levels[z].road:
                miss = abs(n - sum(others) / len(others)) / 110 if others else 0
                choices.append((miss + miss * miss * .12 - room.get((x, y), 0) * 1.3 + self.dice.random(), x, y))
        for _, x, y in sorted(choices):
            if self.fits(kind, sub, x, y, z):
                return x, y
        raise NoRoom(f"no gap for {kind} {sub or ''} in {area}")

    def even(self, p, far):
        n = [far[w].get(p, FAR) for w in self.players]
        return max(n) - min(n)

    def finish(self):
        """Places what the design asked for: shared things first, then buildings, guarded treasure, buildings in gaps and what lies about."""
        far = self.distances()
        bases = {}
        for s in self.each_:
            if isinstance(s["at"], str) and s["at"] != "gap" and s["part"] not in bases:
                bases[s["part"]] = self.goal(f"{self.players[0]}.{s['part']}", "+0", far)
        for s in self.shared_:
            self.put_shared(s)
        if self.grail_at:
            z = self.level_of(self.grail_at)
            far = self.distances()
            spots = [p for p in self.tiles(self.grail_at) if self.free(*p, z) and p not in self.keeps[z] | self.drawn[z] | self.busy[z] | set(self.levels[z].road)
                     and all(self.free(p[0] + i, p[1] + j, z) for i, j in SIDE)]
            if not spots:
                raise NoRoom("no tile for the Grail")
            x, y = min(spots, key=lambda p: self.even((*p, z), far))
            self.grail_at, self.middle["Grail"] = (x, y, z), dict(at=(x, y, z), guard=0)
            self.keeps[z].add((x, y))

        def rank(s):
            return 3 if s["kind"] in LOOSE and not s["guard"] else 1 if s["kind"] in LOOSE else 2 if s["at"] == "gap" else 0
        for k, s in enumerate(sorted(self.each_, key=lambda s: (rank(s), s["at"] if rank(s) == 0 and isinstance(s["at"], int) else 0))):
            if k % 3 == 0 and rank(s) < 3:
                far = self.distances()
            spots, chosen = {}, []
            for who in self.dice.sample(self.players, len(self.players)):
                area, kind, foe = f"{who}.{s['part']}", s["kind"], s["guard"]
                sub, options = ((v[who] if isinstance(v, dict) and set(v) == set(self.players) else v) for v in (s["sub"], s["options"]))
                z, loose = self.level_of(area), kind in LOOSE
                goal = None if s["at"] == "gap" else bases[s["part"]] + int(s["at"]) if isinstance(s["at"], str) else s["at"]
                if goal is None and loose:
                    goal = sum(chosen) / len(chosen) if chosen else self.goal(area, "+400", far)
                try:
                    x, y = self.gap(area, z, kind, sub, chosen, far[who]) if s["at"] == "gap" and not loose else self.choose(area, z, kind, sub, goal, bool(foe), far[who])
                except NoRoom as e:
                    self.missing.append(str(e))
                    continue
                if loose:
                    self.loose(kind, sub, x, y, z, options)
                    front = (x, y)
                    if foe:
                        self.guard(foe, area, *self.enclose(x, y, z, far[who]), z)
                else:
                    self.building(kind, sub, x, y, z, options)
                    front = (x, y + 1)
                    if foe:
                        self.guard(foe, area, *front, z)
                    else:
                        self.busy[z].add(front)
                n = far[who].get((*front, z), FAR)
                chosen.append(n)
                if goal is not None:
                    self.misses.append(abs(n - goal))
                spots[who] = (x, y, z)
            sub = s["sub"] if not isinstance(s["sub"], dict) else "/".join(map(str, s["sub"].values()))
            self.placed.append(dict(part=s["part"], kind=s["kind"], sub=sub, guard=strength(s["guard"]), loose=s["kind"] in LOOSE, spots=spots))
        far = self.distances()
        front = lambda p, loose: p if loose else (p[0], p[1] + 1, p[2])
        for s in self.placed:
            n = [far[w].get(front(p, s["loose"]), 9999) for w, p in s["spots"].items()]
            self.gaps.append(max(n) - min(n) if n else 0)
        for s in self.middle.values():
            self.gaps_shared.append(min(self.even(tuple(s["at"]), far), 9999))

    def put_shared(self, s):
        area, kind, sub, foe = s["part"], s["kind"], s["sub"], s["guard"]
        z, loose, far = self.level_of(area), kind in LOOSE, self.distances()
        lv, room, below = self.levels[z], self.clearance(z), 0 if loose else 1
        reach = self.reach(far, None)
        others = [tuple(m["at"]) for m in self.middle.values()]
        spots = [p for p in self.tiles(area) if (p[0], p[1] + below, z) in reach and (p[0], p[1] + below) not in self.busy[z] | self.keeps[z] | set(lv.road)]
        apart = lambda p: sum(max(0, 5 - max(abs(p[0] - a), abs(p[1] + below - b))) for a, b, c in others if c == z)
        spots.sort(key=lambda p: self.even((p[0], p[1] + below, z), far) / 40 + apart(p) * 2 - (0 if loose else min(room[p], 4) * 1.6) + self.dice.random())
        good = (p for p in spots if (self.free(*p, z) and p not in self.drawn[z] and (self.seal(*p, z, reach) if foe else self.whole({p}, z)) if loose else self.fits(kind, sub, *p, z)))
        good = list(itertools.islice(good, 6 if kind == "town" else 1))
        if not good:
            self.missing.append(f"no place for {s['name']} in {area}")
            return

        def walked(p):
            """How even the distances are with the walls of a town in the way."""
            body = self.fits(kind, sub, *p, z)[5]
            self.solids[z].update(dict.fromkeys(body, "?"))
            far = self.distances()
            for c in body:
                del self.solids[z][c]
            return self.even((p[0], p[1] + 1, z), far)
        x, y = min(good, key=walked) if len(good) > 1 else good[0]
        if loose:
            self.loose(kind, sub, x, y, z, s["options"])
            if foe:
                self.guard(foe, area, *self.enclose(x, y, z, reach), z)
        else:
            self.building(kind, sub, x, y, z, s["options"])
            if foe:
                self.guard(foe, area, x, y + 1, z)
            else:
                self.busy[z].add((x, y + 1))
        self.middle[s["name"]] = dict(at=(x, y + below, z), guard=strength(foe), kind=kind, loose=loose)

    def rating(self):
        """0 is perfectly even. Movement points between the luckiest and the unluckiest player, and what is missing or far from where it should be."""
        shared = self.gaps_shared
        return (sum(self.gaps) / max(1, len(self.gaps)) + max(self.gaps, default=0) / 3 + sum(shared) / max(1, len(shared))
                + sum(max(0, m - 350) for m in self.misses) / max(1, len(self.players)) + 1000 * len(self.missing))

    # --- looks

    def grow(self):
        """Trees and rocks in the gaps that are still left, never across a way."""
        for z, lv in enumerate(self.levels):
            tried = set()
            for _ in range(400):
                room = self.clearance(z)
                spots = [p for p, n in room.items() if n >= 2 and p not in tried]
                if not spots:
                    break
                most = max(room[p] for p in spots)
                start = self.dice.choice(sorted(p for p in spots if room[p] == most))
                tried.add(start)
                body = [start]
                for _ in range(self.dice.randint(2, 6) if most > 2 else self.dice.randint(0, 3)):
                    x, y = self.dice.choice(body)
                    i, j = self.dice.choice(SIDE)
                    q = (x + i, y + j)
                    if room.get(q, 0) >= 2 and q not in body and lv.ground[q[1]][q[0]] == lv.ground[start[1]][start[0]]:
                        body.append(q)
                ring = {(x + i, y + j) for x, y in body for i, j in AROUND} - set(body)
                if not all(self.free(*p, z) for p in ring) or set(body) & self.busy[z]:
                    continue
                letter = self.dice.choice("RMR" if lv.caves else "RTTMR")
                for x, y in body:
                    lv.open[y][x] = False
                    self.clumps[z][x, y] = letter

    def scenery(self):
        """Mountains, trees and rocks on every closed tile."""
        shapes = collections.defaultdict(list)
        for e in self.catalog:
            kind, t = short(e["type"]), e["template"]
            entry, blocked, drawn = footprint(t["mask"])
            if entry is None and blocked and any(kind in s for s in (SMALL, *SCENERY.values())):
                for terrain in e.get("on", []):
                    shapes[terrain].append((kind, short(e["subtype"]), t, blocked, drawn))
        for z, lv in enumerate(self.levels):
            woods, need, bald = noise(self.rng, self.n, 7), {}, []
            for x, y in lv.tiles():
                if lv.open[y][x] or lv.ground[y][x] in "w#" or (x, y) in self.solids[z] or (x, y) in lv.road or (x, y) in self.keeps[z]:
                    continue
                deep = all(not lv.inside(x + i, y + j) or not lv.open[y + j][x + i] for i, j in AROUND)
                need[x, y] = self.clumps[z].get((x, y)) or ("R" if not deep and self.rng.random() < .3 else "M" if woods[y, x] > .52 or lv.caves else "T")
            left, used, placed = dict(need), collections.Counter(), []

            def options(cell, kinds, single):
                letter, ground = left[cell], lv.ground[cell[1]][cell[0]]
                for kind, sub, t, blocked, drawn in shapes[CODE[ground]]:
                    if kind not in kinds or single and len(blocked) > 1:
                        continue
                    for ox, oy in blocked:
                        ax, ay = cell[0] - ox, cell[1] - oy
                        own = [(ax + i, ay + j) for i, j in blocked]
                        if not lv.inside(ax, ay) or any(left.get(c) != letter or lv.ground[c[1]][c[0]] != ground for c in own):
                            continue
                        seen = [(ax + i, ay + j) for i, j in drawn]
                        if any(c in self.keeps[z] for c in seen):      # things behind it must stay visible
                            continue
                        seen = [c for c in seen if lv.inside(*c)]
                        wrong = sum(lv.ground[c[1]][c[0]] != ground for c in seen)
                        bare = sum(c not in need and c not in self.solids[z] for c in seen)
                        yield len(own) * 3 - bare * 1.2 - wrong * 2 - used[t["animation"]] * 1.5 + self.rng.random() * 3, kind, sub, t, ax, ay, own
            # big pieces first, from the back to the front, then single trees and stones in what is left
            for small in (False, True):
                for cell in sorted(left, key=lambda c: (c[1], c[0])):
                    if cell not in left:
                        continue
                    best = max(options(cell, SCENERY[left[cell]], False), key=lambda o: o[0], default=None)
                    if best is None or not small and len(best[6]) < 2:
                        if not small:
                            continue
                        best = max(options(cell, SMALL, True), key=lambda o: o[0], default=None)
                        if best is None:
                            bald.append(cell)
                            continue
                    _, kind, sub, t, ax, ay, own = best
                    used[t["animation"]] += 1
                    for c in own:
                        del left[c]
                    placed.append((kind, sub, t, ax, ay))
            for row in placed:
                self.add(*row, z)
            if bald:
                print(len(bald), "closed tiles stay bare and open on level", z, bald[:8])

    # --- the file

    def header(self):
        players = {}
        for who in self.players:
            hero, town = (next(o for o in self.objects if o["type"] == k and o["options"].get("owner") == who) for k in ("hero", "town"))
            players[who] = dict(allowedFactions=dict(anyOf=["core:" + town["subtype"]]), canPlay="PlayerOrAI", mainHero=hero["instanceName"],
                                heroes={hero["instanceName"]: dict(type=hero["options"]["type"])},
                                mainTown=dict(generateHero=False, x=town["x"], y=town["y"], l=0), randomFaction=False)

        def event(kind, condition, message, other):
            return dict(condition=condition, message=game_text(message), effect=dict(type=kind, messageToSend=game_text(other)))
        events = dict(standardVictory=event("victory", ["standardWin", dict(type="", value=-1)], "core.genrltxt.659", "core.genrltxt.5"),
                      standardDefeat=event("defeat", ["daysWithoutTown", dict(type="", value=7)], "core.genrltxt.7", "core.genrltxt.8"), **self.goals)
        levels = {name: dict(width=self.n, height=self.n, index=i, layer="core:" + name) for i, name in enumerate(("surface", "underground")[:len(self.levels)])}
        return dict(versionMajor=3, versionMinor=0, name=text(self.d.NAME), description=text(self.d.DESCRIPTION), author=text(getattr(self.d, "AUTHOR", "")),
                    difficulty="NORMAL", creationDateTime=int(time.time()), mapLevels=levels, players=players, mods=None, events=[], rumors=[],
                    victoryMessage=text(self.d.VICTORY) if hasattr(self.d, "VICTORY") else game_text("core.vcdesc.0"), victoryIconIndex=11, defeatMessage=game_text("core.lcdesc.0"), defeatIconIndex=3, triggeredEvents=events)

    def save(self, path):
        things = list(self.objects)
        if self.grail_at:
            x, y, z = self.grail_at
            things.append(dict(type="grail", subtype="object", instanceName="grail", x=x, y=y, l=z, options=dict(grailRadius=0)))
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as f:
            f.writestr("header.json", json.dumps(self.header(), indent=1))
            for z, lv in enumerate(self.levels):
                road = lambda p: ROAD[lv.road[p]] + "0_" if p in lv.road else ""
                rows = [[CODE[lv.ground[y][x]] + "0_" + road((x, y)) for x in range(self.n)] for y in range(self.n)]
                f.writestr(("surface", "underground")[z] + "_terrain.json", json.dumps(rows))
            f.writestr("objects.json", json.dumps(things, indent=1))
            names = {o["options"]["name"]: o["options"]["name"] for o in things if o["type"] == "town" and o.get("options", {}).get("name")}
            if names:                                  # the name of a town is a key into the texts of the map
                f.writestr("english.json", json.dumps(names))


def strength(foe):
    return foe[0] if isinstance(foe, (tuple, list)) else foe or 0


def settle(design, state, work, limit=FAR):
    """Lays the map out again until the engine's terrain edges change nothing."""
    fixes, letters, tag = ({}, {}), {v: k for k, v in CODE.items()}, os.getpid()
    draft, fitted = work / f"draft.{tag}.vmap", work / f"fitted.{tag}.vmap"
    try:
        for _ in range(7):
            m = Map(design, state, fixes)
            design.make(m)
            m.finish()
            if m.rating() > limit:
                raise NoRoom("not better")
            m.grow()
            m.save(draft)
            changed = [l.split() for l in kit(work / f"kit.{tag}", "fit", draft, fitted).splitlines() if l.startswith("CHANGED")]
            for _, x, y, z, t in changed:
                fixes[int(z)][int(x), int(y)] = letters[t]
            if not changed:
                break
    finally:
        draft.unlink(missing_ok=True); fitted.unlink(missing_ok=True)
    return m, m.rating() + 30 * len(changed)


def nudge(rng, state, areas):
    """Another try near the best one: another placing, or a few areas moved and resized."""
    new = dict(state, salt=rng.randrange(10 ** 6), shift=dict(state["shift"]))
    if rng.random() < .5:
        for k in rng.sample(sorted(areas), min(len(areas), rng.choice((1, 1, 2)))):
            x, y, size = new["shift"].get(k, (0, 0, 1))
            new["shift"][k] = (x + rng.gauss(0, 1.2), y + rng.gauss(0, 1.2), max(.8, min(1.25, size * rng.uniform(.93, 1.07))))
    return new


def worker(design, work, seconds, out):
    rng, end = random.SystemRandom(), time.time() + seconds
    best, tried, why = json.loads((work / "best.json").read_text()) if (work / "best.json").exists() else None, 0, collections.Counter()
    while time.time() < end:
        state = nudge(rng, best["state"], best["areas"]) if best and rng.random() < .8 else dict(seed=rng.randrange(10 ** 6), salt=rng.randrange(10 ** 6), shift={})
        tried += 1
        try:
            m, score = settle(design, state, work, best["score"] if best else FAR)
        except NoRoom as e:
            why[str(e)] += 1
            continue
        if not best or score < best["score"]:
            best = dict(score=score, state=state, areas=list(m.areas), missing=m.missing, mean=sum(m.gaps) / max(1, len(m.gaps)), most=max(m.gaps, default=0))
    out.write_text(json.dumps(dict(best=best, tried=tried, why=why.most_common(6))))


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    design = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(design)
    return design


def pictures(work, folder, name, levels, size):
    from PIL import Image
    for z in range(levels):
        im = Image.frombytes("RGB", (size * 32, size * 32), (work / f"level{z}").read_bytes(), "raw", "BGRX")
        im.save(folder / f"{name} {('surface', 'underground')[z]}.png")
        im.resize([min(1728, size * 32)] * 2).save(work / f"level{z}.png")
        yield work / f"level{z}.png"


def main():
    global CATALOG, VALUES
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    path, what, *rest = Path(sys.argv[1]).resolve(), *sys.argv[2:]
    CATALOG, VALUES = tables()
    work = path.parent / ".work" / path.stem
    work.mkdir(parents=True, exist_ok=True)
    known = work / "best.json"
    if what == "worker":
        return worker(load(path), work, float(rest[0]), Path(rest[1]))
    if what == "search":
        seconds, jobs = float(rest[0]) if rest else 45, int(rest[1]) if len(rest) > 1 else max(1, min(9, (os.cpu_count() or 2) - 2))
        try:                                           # a mistake in the design shows here once instead of in every process
            m = Map(load(path), dict(seed=1, salt=1, shift={}))
            m.d.make(m)
            m.finish()
        except NoRoom:
            pass
        outs = [work / f"try.{i}.json" for i in range(jobs)]
        runs = [subprocess.Popen([sys.executable, __file__, path, "worker", str(seconds), out]) for out in outs]
        if any([r.wait() for r in runs]):
            sys.exit("A search process failed")
        rows = [json.loads(o.read_text()) for o in outs]
        for o in outs:
            o.unlink()
        for left in work.glob("kit.*"):
            shutil.rmtree(left)
        found = [r["best"] for r in rows if r["best"]]
        why = collections.Counter()
        for r in rows:
            why.update(dict(r["why"]))
        worse = why.pop("not better", 0)
        print(f"{sum(r['tried'] for r in rows)} tries, {worse} less even than the best. Why others could not be laid out:", dict(why.most_common(6)) or "none")
        if not found:
            sys.exit("No try worked. Give the areas more room, or ask for less in the ones named above.")
        best = min(found, key=lambda b: b["score"])
        known.write_text(json.dumps(best))
        print(f"best: score {best['score']:.0f}, gap between players {best['mean']:.0f} on average and {best['most']:.0f} at most, missing: {best['missing'] or 'nothing'}")
    elif what == "build":
        if not known.exists():
            sys.exit("Run search first")
        design = load(path)
        m, _ = settle(design, json.loads(known.read_text())["state"], work)
        if hasattr(design, "finished"):
            design.finished(m)
        if m.goals and not hasattr(design, "VICTORY"):
            print("The design has goals but no VICTORY text, so the lobby shows only the usual victory")
        m.scenery()
        out = path.parent / f"{design.NAME}.vmap"
        m.save(work / "draft.vmap")
        log = kit(work, "fit", work / "draft.vmap", out) + kit(work, "draw", out, work)
        for line in dict.fromkeys(complaints(log)):
            print("ENGINE:", line)
        plan = dict(players=m.players, size=m.n, placed=m.placed, middle=m.middle, towns=m.towns,
                    ground=[["".join(r) for r in lv.ground] for lv in m.levels], roads=[[[lv.road.get((x, y), "") for x in range(m.n)] for y in range(m.n)] for lv in m.levels])
        (work / "plan.json").write_text(json.dumps(plan))
        print(out, len(m.objects), "objects; missing:", m.missing or "nothing")
        for p in pictures(work, path.parent, design.NAME, len(m.levels), m.n):
            print("picture:", p)
        for left in work.glob("kit.*"):
            shutil.rmtree(left)
    elif what == "look":
        from PIL import Image
        x, y, z, size = [*map(int, rest), 14][:4]
        im = Image.open(path.parent / f"{load(path).NAME} {('surface', 'underground')[z]}.png")
        a, b = max(0, x - size // 2), max(0, y - size // 2)
        im.crop((a * 32, b * 32, (a + size) * 32, (b + size) * 32)).resize((size * 64, size * 64)).save(work / "look.png")
        print(f"{work / 'look.png'} shows columns {a} to {a + size - 1} and rows {b} to {b + size - 1}")
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
