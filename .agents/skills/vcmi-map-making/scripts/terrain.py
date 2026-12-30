"""An irregular land from areas placed by hand: ragged borders, winding ways, lakes and caves. Makes the tiles, not the things."""
import heapq, random
import numpy as np

SIDE = [(1, 0), (-1, 0), (0, 1), (0, -1)]
AROUND = SIDE + [(1, 1), (1, -1), (-1, 1), (-1, -1)]
# One letter per terrain; "#" is solid rock
LETTER = dict(grass="g", dirt="d", sand="a", snow="n", swamp="s", rough="r", subterranean="u", lava="v", water="w", rock="#")
COST = dict(g=100, d=100, a=150, n=150, s=175, r=125, u=100, v=100, w=100)      # movement points per tile
ROAD_LETTER = dict(dirt="d", gravel="g", cobblestone="c")
ROAD_COST = dict(d=75, g=65, c=50)
PATCH = dict(g="d", d="g", r="d", s="g")                                          # a second terrain in patches


class NoRoom(ValueError):
    """This try cannot work; another seed may."""


def noise(rng, n, scale):
    """Smooth random values from 0 to 1."""
    k = int(n / scale) + 3
    g = np.array([[rng.random() for _ in range(k)] for _ in range(k)])
    t = np.arange(n) / scale
    i = t.astype(int)
    f = t - i
    f = f * f * (3 - 2 * f)
    a = g[i][:, i] * (1 - f) + g[i][:, i + 1] * f
    b = g[i + 1][:, i] * (1 - f) + g[i + 1][:, i + 1] * f
    return a * (1 - f[:, None]) + b * f[:, None]


def lonely(ground):
    """Tiles that are in no 2x2 block of their own terrain; beyond the edge everything matches."""
    n = len(ground)
    g = np.pad(np.array(ground), 1, constant_values="?")
    fine = np.zeros((n + 2, n + 2), bool)
    for t in np.unique(g):
        if t != "?":
            same = (g == t) | (g == "?")
            block = same[:-1, :-1] & same[1:, :-1] & same[:-1, 1:] & same[1:, 1:]
            for a in (0, 1):
                for b in (0, 1):
                    fine[a:n + 1 + a, b:n + 1 + b] |= block & (g[a:n + 1 + a, b:n + 1 + b] == t)
    ys, xs = np.nonzero(~fine[1:-1, 1:-1])
    return list(zip(xs.tolist(), ys.tolist()))


def smooth(ground):
    """Every tile ends up in a 2x2 block of its own terrain, which the engine's edges need."""
    n = len(ground)
    for _ in range(12):
        wrong = lonely(ground)
        if not wrong:
            return
        for x, y in wrong:
            near = [ground[y + j][x + i] for i, j in AROUND if 0 <= x + i < n and 0 <= y + j < n]
            ground[y][x] = max(sorted(set(near) - {ground[y][x]}) or [ground[y][x]], key=near.count)


class Level:
    def __init__(self, n, rng):
        self.n, self.rng = n, rng
        self.area = [[None] * n for _ in range(n)]     # the area each tile belongs to
        self.open = [[False] * n for _ in range(n)]
        self.ground = [["g"] * n for _ in range(n)]
        self.road = {}
        self.ways, self.passes, self.cuts = set(), {}, []
        self.anchors = {}                              # a tile in the largest open part of each area
        self.caves = False
        self.bend = noise(rng, n, 2.4) ** 2 * 11 + noise(rng, n, 6) * 3

    def inside(self, x, y, edge=0):
        return edge <= x < self.n - edge and edge <= y < self.n - edge

    def tiles(self):
        return ((x, y) for y in range(self.n) for x in range(self.n))

    def nearest(self, spots, wx, wy):
        """For each tile the nearest and second nearest area, by warped distance."""
        x, y = np.arange(self.n)[None, :] + wx, np.arange(self.n)[:, None] + wy
        far = np.stack([np.hypot(x - a, y - b) / size for a, b, size, _ in spots.values()])
        return np.argsort(far, axis=0)[0], np.sort(far, axis=0)

    def warp(self, big, small, much):
        k = max(.6, (self.n / 72) ** .5)
        return [(noise(self.rng, self.n, big) - .5) * 9 * k + (noise(self.rng, self.n, small) - .5) * much * k for _ in (0, 1)]

    def shape_surface(self, areas, lakes):
        n, rng = self.n, self.rng
        wx, wy = self.warp(11, 4.5, 4)
        thick, clump, edge, patch = noise(rng, n, 6), noise(rng, n, 3.6), noise(rng, n, 5), noise(rng, n, 5)
        names = list(areas)
        first, near = self.nearest(areas, wx, wy)
        lake = np.zeros((n, n), bool)
        for x, y, r in lakes:
            lake |= np.hypot(np.arange(n)[None, :] + wx * 1.2 - x, (np.arange(n)[:, None] + wy * 1.2 - y) * rng.uniform(.9, 1.5)) < r
        for x, y in self.tiles():
            name = names[first[y, x]]
            ground = areas[name][3]
            self.area[y][x] = name
            border = min(x, y, n - 1 - x, n - 1 - y)
            shut = near[1, y, x] - near[0, y, x] < 1.4 + 3.4 * thick[y, x] ** 1.5 if len(names) > 1 else False
            shut = shut or border < 1 + 3.2 * edge[y, x] or clump[y, x] > .75
            self.open[y][x] = not shut and not lake[y, x]
            self.ground[y][x] = "w" if lake[y, x] else PATCH.get(ground, ground) if patch[y, x] > .74 else ground
        smooth(self.ground)
        self.separate()
        for k in names:
            self.keep_largest(k, areas[k][:2])

    def shape_caves(self, areas, clear):
        """clear: gate tiles that need room around them."""
        n, rng = self.n, self.rng
        self.caves = True
        wx, wy = self.warp(9, 3.6, 7)
        rough, clump, self.patch = noise(rng, n, 3.5), noise(rng, n, 2.7), noise(rng, n, 4.5)
        names = list(areas)
        self.floor = {k: v[3] for k, v in areas.items()}
        self.stones = set()                            # closed by scenery on open ground
        first, near = self.nearest(areas, wx, wy)
        for x, y in self.tiles():
            self.area[y][x] = names[first[y, x]]
            self.open[y][x] = bool(near[0, y, x] < .8 + .4 * rough[y, x] and (len(names) < 2 or near[1, y, x] - near[0, y, x] > .3) and self.inside(x, y, 3))
            if self.open[y][x] and clump[y, x] > .76:
                self.open[y][x] = False
                self.stones.add((x, y))
        safe = set()
        for name, x, y in clear:
            for i in range(-2, 3):
                for j in range(-2, 4):
                    if self.inside(x + i, y + j, 2):
                        self.area[y + j][x + i] = name
                        self.open[y + j][x + i] = True
                        safe.add((x + i, y + j))
        self.separate(safe)
        for k in names:
            self.keep_largest(k, areas[k][:2])

    def separate(self, safe=()):
        """Closes the tiles where two areas touch; safe tiles stay open."""
        shut = [(x, y) for x, y in self.tiles() if self.open[y][x] and (x, y) not in safe and (self.ground[y][x] in "w#" or any(
            self.inside(x + i, y + j) and self.open[y + j][x + i] and self.area[y + j][x + i] != self.area[y][x] for i, j in AROUND))]
        for x, y in shut:
            self.open[y][x] = False

    def keep_largest(self, name, at):
        """Closes all but the largest connected part of an area."""
        left = {(x, y) for x, y in self.tiles() if self.open[y][x] and self.area[y][x] == name}
        parts = []
        while left:
            todo = [min(left)]
            left.discard(todo[0])
            part = set(todo)
            while todo:
                x, y = todo.pop()
                for i, j in SIDE:
                    p = (x + i, y + j)
                    if p in left:
                        left.discard(p); part.add(p); todo.append(p)
            parts.append(part)
        if not parts:
            raise NoRoom("no open ground in " + name)
        best = max(parts, key=len)
        for part in parts:
            if part is not best:
                for x, y in part:
                    self.open[y][x] = False
        self.anchors[name] = min(sorted(best), key=lambda p: (p[0] - at[0]) ** 2 + (p[1] - at[1]) ** 2)

    def way(self, start, end, areas, shut):
        """A winding way along rows and columns, which is how roads join; it cuts through what separates two areas."""
        best, back, queue = {start: 0}, {}, [(0, start)]
        while queue:
            n, p = heapq.heappop(queue)
            if p == end:
                path = [p]
                while p in back:
                    p = back[p]; path.append(p)
                return path[::-1]
            if n > best[p]:
                continue
            for i, j in SIDE:
                x, y = q = (p[0] + i, p[1] + j)
                if not self.inside(x, y, 2) or q in shut or self.area[y][x] not in areas or self.ground[y][x] == "w":
                    continue
                bend = float(self.bend[y, x])
                c = .35 if q in self.road else 1 + bend if self.open[y][x] else 9 + bend * (3 if self.caves else 0)
                if n + c < best.get(q, 1e9):
                    best[q] = n + c; back[q] = p
                    heapq.heappush(queue, (n + c, q))
        raise NoRoom(f"no way between {areas}; do the areas border each other?")

    def link(self, a, b, road=None, shut=()):
        """Opens one way between two neighbouring areas and returns the tile at the border, where a guard closes it."""
        path = self.way(self.anchors[a], self.anchors[b], (a, b), shut)
        cut = [p for p in path if not self.open[p[1]][p[0]]]
        for x, y in cut:
            self.open[y][x] = True
        crossings = [i for i, (p, q) in enumerate(zip(path, path[1:])) if self.area[p[1]][p[0]] != self.area[q[1]][q[0]]]
        if not cut or len(crossings) != 1:
            raise NoRoom(f"the way between {a} and {b} does not cross the border exactly once")
        self.ways |= set(path)
        self.cuts += cut
        self.passes[a, b] = path[crossings[0]]
        if road:
            for p in path:
                self.road.setdefault(p, road)
        return self.passes[a, b]

    def finish_caves(self):
        """Rock where nothing is open, wide enough for its edges."""
        n = self.n
        todo, near = [p for p in self.tiles() if self.open[p[1]][p[0]]], set()
        while todo:                                    # stones away from open ground become rock
            x, y = todo.pop()
            for i, j in SIDE:
                p = (x + i, y + j)
                if p in self.stones and p not in near:
                    near.add(p); todo.append(p)
        for x, y in self.tiles():
            self.ground[y][x] = self.floor[self.area[y][x]] if self.open[y][x] or (x, y) in near else "#"
        square = lambda x, y, fits: any(all(fits(x + a + i, y + b + j) for i in (0, 1) for j in (0, 1)) for a in (-1, 0) for b in (-1, 0))
        for _ in range(8):
            grown = False
            for x, y in self.tiles():                  # widen where the ground is too thin
                if self.inside(x, y, 1) and self.ground[y][x] != "#" and not square(x, y, lambda a, b: self.ground[b][a] != "#"):
                    for i, j in ((1, 0), (0, 1), (1, 1)):
                        if self.ground[y + j][x + i] == "#" and self.inside(x + i, y + j, 2):
                            self.ground[y + j][x + i] = self.ground[y][x]; self.open[y + j][x + i] = True; grown = True
            rock = [(x, y) for x, y in self.tiles() if self.ground[y][x] == "#" and not square(x, y, lambda a, b: not self.inside(a, b) or self.ground[b][a] == "#")]
            for x, y in rock:                          # thin rock becomes ground with stones on it
                self.ground[y][x] = "u"
            if not grown and not rock:
                break
        for x, y in self.tiles():
            if self.ground[y][x] != "#" and not .3 < self.patch[y, x] < .74:
                self.ground[y][x] = "d" if self.patch[y, x] < .5 else "v"
        soft = [list(row) for row in self.ground]
        smooth(soft)
        for x, y in self.tiles():
            if self.ground[y][x] != "#" and soft[y][x] != "#":
                self.ground[y][x] = soft[y][x]
        self.separate(self.ways)

    def mend(self, fixes):
        """Takes over the terrain the engine's edges asked for; ways get more ground around them instead of rock on them."""
        for (x, y), t in fixes.items():
            if t in "w#" and (x, y) in self.ways:
                for i in range(-2, 3):
                    for j in range(-2, 3):
                        if self.inside(x + i, y + j, 1) and self.ground[y + j][x + i] in "w#":
                            self.ground[y + j][x + i] = "u" if self.caves else "g"
            else:
                self.ground[y][x] = t
                if t in "w#":
                    self.open[y][x] = False
