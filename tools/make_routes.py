#!/usr/bin/env python3
"""tools/make_routes.py [game dir] -- writes dist/treadmill_routes.txt: the curated walking routes of ROUTES below, laid along the
game's own path nodes (NODES*.DAT of models/gta3.img). Each route is a list of landmarks (x, y); the walk between two landmarks is the
cheapest way through one graph of pedestrian nodes (pavements, preferred) and car nodes (roads, walked near the right-hand kerb),
joined wherever a pavement node and a road node are close. Edit ROUTES and run again, or edit the text file by hand."""
import heapq, math, os, struct, sys

GAME = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("GAME_DIR") or sys.exit("usage: make_routes.py <game dir> (or set GAME_DIR)")
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "dist", "treadmill_routes.txt")
LANE = 5.4          # metres per lane
ROAD_COST = 1.5     # a metre of road counts this much against a metre of pavement
JOIN = 14.0         # a pavement node and a road node this close are joined
JOIN_COST = 2.0

# id (the key progress is saved under: keep it when renaming), name, description, landmarks
ROUTES = [
    ("ganton_downtown", "Ganton to Pershing Square", "Warm-up: out of Grove Street, through Idlewood to the city hall square.",
     [(2488, -1667), (1480, -1740)]),
    ("grove_beach", "Grove Street to the Beach", "Across south Los Santos to the pier and the ferris wheel.",
     [(2488, -1667), (1480, -1740), (837, -1790), (380, -2020)]),
    ("vinewood_sign", "Downtown to the Vinewood Sign", "Uphill through downtown and Vinewood to the sign in Mulholland.",
     [(1480, -1740), (1350, -1280), (1400, -860)]),
    ("ls_beaches", "Los Santos Seafront", "From the airport side along Verona Beach and Santa Maria to Rodeo.",
     [(1530, -2170), (837, -1790), (380, -2020), (330, -1520)]),
    ("lv_strip", "The Las Venturas Strip", "Past every casino from Come-A-Lot north to the Old Venturas Strip.",
     [(2180, 960), (2080, 1680), (2130, 2380), (2440, 2370)]),
    ("sf_hills", "San Fierro Hills", "Doherty, Chinatown, the crooked street and down to Pier 69.",
     [(-2026, 160), (-2190, 700), (-2090, 930), (-1700, 1340)]),
    ("gant_bridge", "Gant Bridge Crossing", "From Juniper Hollow over the red bridge to Bayside.",
     [(-2400, 1000), (-2680, 1300), (-2680, 2150), (-2500, 2350)]),
    ("chiliad", "Mount Chiliad Climb", "From Angel Pine up the mountain trail to the summit.",
     [(-2150, -2400), (-2320, -1630)]),
    ("red_county", "Red County Villages", "Palomino Creek, Montgomery, Dillimore and Blueberry by country road.",
     [(2300, 50), (1300, 300), (660, -560), (200, -150)]),
    ("desert", "Bone County Desert", "Fort Carson, the Sherman Dam, Las Barrancas and El Quebrados.",
     [(-200, 1100), (-700, 2050), (-800, 1500), (-1480, 2630)]),
    ("ls_sf", "Los Santos to San Fierro", "Long haul: Grove Street west through Flint County to the Doherty garage.",
     [(2488, -1667), (-2026, 160)]),
    ("grand_tour", "San Andreas Grand Tour", "Marathon: Los Santos, San Fierro, the desert, Las Venturas and home again.",
     [(2488, -1667), (-2026, 160), (-2680, 2150), (-1480, 2630), (-200, 1100), (2080, 1680), (2300, 50), (2488, -1667)]),
]

def img_files(path):
    with open(path, "rb") as f:
        assert f.read(4) == b"VER2"
        n = struct.unpack("<I", f.read(4))[0]
        ents = [struct.unpack("<IHH24s", f.read(32)) for _ in range(n)]
        for off, size, _, name in ents:
            name = name.split(b"\0")[0].decode("latin1").lower()
            if name.startswith("nodes") and name.endswith(".dat"):
                f.seek(off * 2048)
                yield int(name[5:-4]), f.read(size * 2048)

class Node:
    __slots__ = ("x", "y", "z", "ped", "adj", "half")
    def __init__(s, x, y, z, ped): s.x, s.y, s.z, s.ped, s.adj, s.half = x, y, z, ped, [], 0.0

def load():
    nodes = {}   # (area, id) -> Node
    raw = {}
    for area, d in img_files(os.path.join(GAME, "models", "gta3.img")):
        nn, nveh, nped, nnavi, nlinks = struct.unpack_from("<5I", d, 0)
        o = 20; recs = []
        for i in range(nn):
            _, _, x, y, z, _, link, a, nid, width, _, flags = struct.unpack_from("<IIhhhhHHHBBI", d, o + i * 28)
            recs.append((link, flags & 15, flags))
            if flags & 0x80: continue                      # boats
            nodes[(area, nid)] = Node(x / 8, y / 8, z / 8, i >= nveh)
        o += nn * 28
        navi = [struct.unpack_from("<hhHHbbI", d, o + i * 14) for i in range(nnavi)]
        o += nnavi * 14
        links = [struct.unpack_from("<HH", d, o + i * 4) for i in range(nlinks)]
        o += nlinks * 4 + 768
        navilinks = [struct.unpack_from("<H", d, o + i * 2)[0] for i in range(nlinks)]
        raw[area] = (recs, navi, links, navilinks, nveh)
    for area, (recs, navi, links, navilinks, nveh) in raw.items():
        for i, (link, cnt, flags) in enumerate(recs):
            a = nodes.get((area, i))
            if not a: continue
            for k in range(link, link + cnt):
                b = nodes.get(links[k])
                if not b or b.ped != a.ped: continue
                a.adj.append((b, 1.0 if a.ped else ROAD_COST))
                if i < nveh:                               # the road's half width from the link's lanes
                    nv = navilinks[k]; na = raw.get(nv >> 10)
                    if na and (nv & 1023) < len(na[1]):
                        f = na[1][nv & 1023][6]; l, r, med = (f >> 8) & 7, (f >> 11) & 7, (f & 255) / 16
                        half = max(l, r) * LANE + med / 2 if l and r else (l + r) * LANE / 2
                        a.half = max(a.half, half)
    # join pavements and roads
    cell = {}
    for n in nodes.values():
        if not n.ped: cell.setdefault((int(n.x // JOIN), int(n.y // JOIN)), []).append(n)
    for n in nodes.values():
        if not n.ped: continue
        cx, cy = int(n.x // JOIN), int(n.y // JOIN)
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for m in cell.get((cx + dx, cy + dy), ()):
                    if abs(m.z - n.z) < 4 and math.hypot(m.x - n.x, m.y - n.y) < JOIN:
                        n.adj.append((m, JOIN_COST)); m.adj.append((n, JOIN_COST))
    # only the largest connected piece: landmarks must not snap to an island of nodes nothing leads to
    left = set(nodes.values()); main = set()
    while left:
        seed = left.pop(); comp = {seed}; todo = [seed]
        while todo:
            for m, _ in todo.pop().adj:
                if m not in comp: comp.add(m); todo.append(m)
        left -= comp
        if len(comp) > len(main): main = comp
    return list(main)

def dist(a, b): return math.sqrt((a.x - b.x) ** 2 + (a.y - b.y) ** 2 + (a.z - b.z) ** 2)

def nearest(nodes, x, y):
    return min((n for n in nodes if n.adj), key=lambda n: (n.x - x) ** 2 + (n.y - y) ** 2)

def astar(a, b):
    best = {a: 0.0}; prev = {}; heap = [(dist(a, b), 0, a)]; tie = 0; done = set()
    while heap:
        _, _, n = heapq.heappop(heap)
        if n is b: break
        if n in done: continue
        done.add(n)
        for m, c in n.adj:
            g = best[n] + dist(n, m) * c
            if g < best.get(m, 1e18):
                best[m] = g; prev[m] = n; tie += 1
                heapq.heappush(heap, (g + dist(m, b), tie, m))
    if b not in prev and a is not b: return None
    out = [b]
    while out[-1] is not a: out.append(prev[out[-1]])
    return out[::-1]

def polyline(path):
    """nodes -> points: road nodes moved to the right-hand kerb, sharp corners rounded, points at most 12 m apart"""
    pts = []
    for i, n in enumerate(path):
        x, y = n.x, n.y
        if not n.ped and n.half > 2:
            p, q = path[max(i - 1, 0)], path[min(i + 1, len(path) - 1)]
            dx, dy = q.x - p.x, q.y - p.y; l = math.hypot(dx, dy)
            if l > 0.1:
                off = n.half - 1.3
                x += dy / l * off; y -= dx / l * off
        pts.append((x, y, n.z))
    out = [pts[0]]
    for i in range(1, len(pts) - 1):
        a, b, c = pts[i - 1], pts[i], pts[i + 1]
        la, lc = math.dist(a, b), math.dist(b, c)
        if la < 0.5 or lc < 0.5: continue
        cosang = sum((b[k] - a[k]) * (c[k] - b[k]) for k in range(3)) / (la * lc)
        if cosang > 0.95: out.append(b); continue
        da, dc = min(3.0, la * 0.4), min(3.0, lc * 0.4)
        out.append(tuple(b[k] + (a[k] - b[k]) * da / la for k in range(3)))
        out.append(tuple(b[k] + (c[k] - b[k]) * dc / lc for k in range(3)))
    out.append(pts[-1])
    fine = [out[0]]
    for p in out[1:]:
        a = fine[-1]; l = math.dist(a, p); n = max(1, math.ceil(l / 12))
        for j in range(1, n + 1): fine.append(tuple(a[k] + (p[k] - a[k]) * j / n for k in range(3)))
    return fine

def main():
    nodes = load()
    print(len(nodes), "nodes,", sum(n.ped for n in nodes), "pedestrian")
    with open(OUT, "w", newline="\r\n") as f:
        f.write("; Walking routes of the treadmill mod. One block per route:\n;   route <id>      the key its progress is saved under\n"
                ";   name <text>     shown in the menu\n;   desc <text>     shown under the name\n;   x y z           one line per point, in walking order\n"
                ";   end\n; z is only a hint: the walker is put on the ground at x y. Made by tools/make_routes.py.\n\n")
        for rid, name, desc, marks in ROUTES:
            path = []
            for (ax, ay), (bx, by) in zip(marks, marks[1:]):
                leg = astar(nearest(nodes, ax, ay), nearest(nodes, bx, by))
                if leg is None: sys.exit(f"{rid}: no way from {ax},{ay} to {bx},{by}")
                path += leg[1:] if path else leg
            pts = polyline(path)
            length = sum(math.dist(a, b) for a, b in zip(pts, pts[1:]))
            ped = sum(n.ped for n in path) / len(path)
            print(f"{rid:16} {length / 1000:6.2f} km  {len(pts):5} points  {ped * 100:3.0f}% pavement  z {min(p[2] for p in pts):.0f}..{max(p[2] for p in pts):.0f}")
            f.write(f"route {rid}\nname {name}\ndesc {desc}\n")
            for x, y, z in pts: f.write(f"{x:.1f} {y:.1f} {z:.1f}\n")
            f.write("end\n\n")

main()
