#!/usr/bin/env python3
"""Find surfaces that z-fight: overlapping, coplanar or nearly so, seen from the same side, not buried.
Covers everything a map draws: boxes, turned boxes, shapes and models (their real triangles).

Usage: python3 -I .claude/skills/map-editing/check_zfight.py <after.txt> [--before <before.txt>]
                  [--area <x0 y0 z0 x1 y1 z1>]... [--gap <m>] [--package <folder>] [--jobs <n>]
       (exit 0: none found; 1: pairs found; 2: bad input, or something could not be checked)

The inputs are `--dump-scene` files (not `--dump-scene-diff`: those have no map lines). With --before
only pairs with a new, moved or re-materialed object are reported (seconds); without it the whole map
(minutes on a map of 100 000 boxes). It can't see a material whose own keys or shader changed (the
object still names the same one): use --area where it is used, or the whole map.
--area: the pairs whose overlap touches this box (metres), whether they were there before or not: for
the surfaces a removed object covered (give its bounds). May be repeated; together with --before both
kinds of pairs are reported.
--gap: the largest distance between two surfaces that counts (default 0.02 m). --package: the map's
folder, when the path in the dump doesn't lead there from here. --jobs: worker processes (default: the
CPU count), never more than 4 nor more than the available memory holds (said on stderr when --jobs is
lowered); at least one process always works.
A run whose dumps are large (over 20 MB together) waits until no other such run of this user is going;
those of the whole map and those of a change or an area wait only for their own kind.

One depth step is about z^2 / 168 km at z metres (24-bit depth, 1 cm near plane), so a gap starts to
fight at about sqrt(gap * 168000) m: printed per pair. Pairs are grouped by their two map lines (a
`repeat` line: one row).

What counts:
- Surfaces looking in opposite directions fight only when one is two-sided (`cull none`, a glTF
  doubleSided material). Surfaces more than 2 degrees apart just intersect: no fight.
- Coplanar surfaces of one material are reported only when it is textured (a map, or a shader that
  reads TEXCOORD): computed from the world position, both shade the same.
- A spot inside an opaque box or shape is buried. See-through materials and models bury nothing.
  An overlap is asked at some dozens of spots, so a small opening over a large one can be missed: --area asks
  its part inside the area as well.
- A model is also checked against itself, up to 1 mm, once per file and scale.
Objects are checked where the map places them, not where the game moves them.

The geometry repeats the runtime's (RotationYpr, TurnedBoxMake, ShapeBuild, ShapePieces in
runtime/monolith_scene.c): each object is compared with the bounds in the dump, and one that differs,
or a model file this can't read, is listed as NOT CHECKED.
"""
import argparse, base64, gc, itertools, json, math, mmap, multiprocessing, os, re, struct, sys, urllib.parse

try:
    import fcntl
except ImportError:                 # (not on Windows: runs don't wait for each other there)
    fcntl = None

CELL = 4.0              # m: the grid objects are looked up in
BLOCK = 8.0             # m: objects are worked through in blocks of this size
BIG = 2048              # an object in more cells is tested against everything
COS_MAX = math.cos(math.radians(2))
SAME_PLANE = 1e-4       # m: coplanar but for float rounding
ROUND = 3e-5            # m: what the map's 32-bit coordinates may add to a gap
MIN_WIDTH = 0.001       # m: a thinner overlap is rounding
MIN_AREA = 1e-4         # m2 per pair of objects
SELF_GAP = 0.001        # m: within one model
FRONT = 0.001           # m: how far in front of the surfaces "is it buried" is asked
CACHE_FACES = 100000    # faces of boxes and shapes a process keeps (about 1 KB each)
JOBS_MAX = 4            # worker processes, however many are asked for
JOBS_UNKNOWN = 2        # ... where the available memory can't be read
RESERVE_MB = 2048       # memory left to the rest of the system
WORKER_MB = 200         # a worker's own memory, on top of its copy of the scene
LARGE_BYTES = 20e6      # dumps above this together: one such run at a time
MANY = 150000           # objects around a change or an area: above, the run takes the memory of a whole-map run
CHUNK = 1 << 23         # characters of a dump read at a time
REGION_CELL = 8.0       # m: the coarse grid (x, z) that says which objects of the dump are near the ones to check
REGION_CELLS = 512      # ... at most this many a side
HEX3 = r'((?: \S+){3})'
TURN = re.compile(rf'rot{HEX3} center{HEX3} size{HEX3}')
TAIL = re.compile(r' line (.+?) group (-?\d+) material (-?\d+)')


class Bad(Exception):
    pass


# --- Vectors

def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def along(p, n, t): return (p[0] + n[0] * t, p[1] + n[1] * t, p[2] + n[2] * t)


def axes_ypr(deg):
    """The columns of Ry * Rx * Rz (yaw, pitch, roll), as the runtime turns boxes, shapes and models."""
    y, x, z = (math.radians(v) for v in deg)
    cy, sy, cx, sx, cz, sz = math.cos(y), math.sin(y), math.cos(x), math.sin(x), math.cos(z), math.sin(z)
    return ((cy * cz + sy * sx * sz, cx * sz, -sy * cz + cy * sx * sz),
            (-cy * sz + sy * sx * cz, cx * cz, sy * sz + cy * sx * cz), (sy * cx, -sx, cy * cx))


def axes_quat(q):
    x, y, z, w = q
    return ((1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)),
            (2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)),
            (2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)))


def place(axes, origin, p):
    return tuple(origin[i] + axes[0][i] * p[0] + axes[1][i] * p[1] + axes[2][i] * p[2] for i in range(3))


WORLD = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def bounds_of(points):
    return (tuple(min(p[i] for p in points) for i in range(3)), tuple(max(p[i] for p in points) for i in range(3)))


def differs(a, b, tolerance):
    return any(abs(a[s][i] - b[s][i]) > tolerance for s in (0, 1) for i in range(3))


# --- Materials: what the dump leaves out is read from the map text

class Look:
    """How a material is drawn. cull: 'back', 'front', 'none'."""
    def __init__(self, name, cull='back', textured=False, solid=True):
        self.name, self.cull, self.textured, self.solid = name, cull, textured, solid


def words(line):
    return [a or b for a, b in re.findall(r'"([^"]*)"|([^\s"#]+)|#.*', line) if a or b]


# (a first word that isn't one of these can't matter; most lines are boxes)
USED = re.compile(r'[\s"]*(?:import|material|in)')


def map_lines(path, seen):
    """The words of the lines that can say something about a material, imports followed."""
    real = os.path.realpath(path)
    if real in seen:
        return
    seen.add(real)
    with open(path, encoding='utf-8', errors='replace') as f:
        text = f.read().splitlines()
    for line in text:
        t = words(line) if USED.match(line) else ()
        if len(t) > 1 and t[0] == 'import':
            yield from map_lines(os.path.join(map_lines.root, t[1]), seen)
        elif t:
            yield t


def read_looks(map_path):
    map_lines.root = os.path.dirname(map_path)
    keys, shader_uv = {}, {}
    for t in map_lines(map_path, set()):
        if t[0] == 'in' and t[2:3] == ['material']:
            t = t[2:]
        if t[0] == 'material' and len(t) > 1:
            k = keys.setdefault(t[1], {})
            for i in range(2, len(t) - 1):
                if t[i] in ('cull', 'transparency', 'blend', 'alpha_cutoff', 'shader', 'albedo_map', 'normal_map',
                            'orm_map', 'emission_map'):
                    k[t[i]] = t[i + 1]
    looks = {}
    for name, k in keys.items():
        shader = k.get('shader')
        if shader and shader not in shader_uv:
            try:
                with open(os.path.join(map_lines.root, shader), encoding='utf-8', errors='replace') as f:
                    code = re.sub(r'//[^\n]*|/\*.*?\*/', '', f.read(), flags=re.S)
                shader_uv[shader] = 'TEXCOORD' in code
            except OSError:
                shader_uv[shader] = True
        maps = any(m in k for m in ('albedo_map', 'normal_map', 'orm_map', 'emission_map'))
        cutoff = k.get('alpha_cutoff', '1')
        cutout = ('albedo_map' in k or bool(shader)) and not re.fullmatch(r'0*\.?0*', cutoff)
        looks[name] = Look(name, k.get('cull', 'back'), maps or bool(shader and shader_uv[shader]),
                           k.get('transparency', 'off') == 'off' and 'blend' not in k and not cutout)
    return looks


# --- Shapes: the runtime's unit pieces (ShapeBuild), as convex faces wound counter-clockwise from outside

SEGS, RINGS, CAP_RINGS = 32, 16, 8
CUBE = [[(s, a, b) for a, b in q] for s, q in ((0.5, ((-.5, -.5), (.5, -.5), (.5, .5), (-.5, .5))),
                                               (-0.5, ((-.5, -.5), (-.5, .5), (.5, .5), (.5, -.5))))]
CUBE = CUBE + [[(p[2], p[0], p[1]) for p in q] for q in CUBE] + [[(p[1], p[2], p[0]) for p in q] for q in CUBE]


def ring(rho, y, frac=0.0):
    a = [2 * math.pi * (k % SEGS + frac) / SEGS for k in range(SEGS)]
    return [(-math.sin(v) * rho, y, -math.cos(v) * rho) for v in a]


def band(low, high):
    """Between two rings, low below high; a ring of one radius-0 point gives triangles."""
    out = []
    for k in range(SEGS):
        n = (k + 1) % SEGS
        if len(low) == 1:
            out.append([low[0], high[n], high[k]])
        elif len(high) == 1:
            out.append([low[k], low[n], high[0]])
        else:       # two triangles, as drawn: a band of a scaled sphere is flat per quad only by symmetry
            out += [[low[k], low[n], high[n]], [low[k], high[n], high[k]]]
    return out


def disc(y, up):
    r = ring(0.5, y)
    return [r if up else r[::-1]]


def cap(up):
    s = 1.0 if up else -1.0
    rings = [ring(0.5 * math.cos(0.5 * math.pi * r / CAP_RINGS), s * math.sin(0.5 * math.pi * r / CAP_RINGS))
             for r in range(CAP_RINGS)] + [[(0.0, s, 0.0)]]
    if not up:
        rings.reverse()
    return [f for r in range(CAP_RINGS) for f in band(rings[r], rings[r + 1])]


def sphere():
    rings = [[(0.0, -0.5, 0.0)]] + [ring(0.5 * math.sin(math.pi * r / RINGS), -0.5 * math.cos(math.pi * r / RINGS))
                                    for r in range(1, RINGS)] + [[(0.0, 0.5, 0.0)]]
    return [f for r in range(RINGS) for f in band(rings[r], rings[r + 1])]


SIDE = band(ring(0.5, -0.5), ring(0.5, 0.5))
TOP = [(-.5, 0.0, -.5), (-.5, 0.0, .5), (.5, 0.0, .5), (.5, 0.0, -.5)]
PIECES = {
    'cube': CUBE, 'sphere': sphere(), 'cylinder': SIDE + disc(0.5, True) + disc(-0.5, False),
    'cone': band(ring(0.5, -0.5), [(0.0, 0.5, 0.0)]) + disc(-0.5, False), 'side': SIDE, 'up': cap(True),
    'down': cap(False), 'plane': [TOP, TOP[::-1]],
}


def shape_faces(kind, size):
    """A shape's faces in its own frame (metres from its centre)."""
    sx, sy, sz = size
    if kind == 'capsule':
        c = min(min(sx, sz) * 0.5, sy * 0.5)
        side, up = sy - 2 * c, sy * 0.5 - c
        parts = ([('side', 0.0, side)] if side > 0 else []) + [('up', up, c), ('down', -up, c)]
    elif kind == 'plane':
        parts = [('plane', 0.0, 1.0)]
    elif kind in PIECES and kind not in ('side', 'up', 'down'):
        parts = [(kind, 0.0, sy)]
    else:
        raise Bad(f'unknown shape kind "{kind}"')
    return [[(p[0] * sx, at + p[1] * h, p[2] * sz) for p in f] for name, at, h in parts for f in PIECES[name]]


def shape_holds(kind, size, p):
    """Is a point of the shape's own frame inside it?"""
    h = [v * 0.5 for v in size]
    if kind == 'plane' or min(h) <= 0 or abs(p[1]) > h[1] + (ROUND if kind == 'cube' else 0.0):
        return False
    round_ = (p[0] / h[0]) ** 2 + (p[2] / h[2]) ** 2
    if kind == 'cube':
        return abs(p[0]) <= h[0] + ROUND and abs(p[2]) <= h[2] + ROUND
    # (the drawn mesh lies inside the true round: at most this much smaller)
    inside = math.cos(math.pi / SEGS) ** 2
    if kind == 'cylinder':
        return round_ < inside
    if kind == 'cone':
        return round_ < inside * ((h[1] - p[1]) / size[1]) ** 2
    inside = math.cos(math.pi / RINGS) ** 2 * inside
    if kind == 'sphere':
        return round_ + (p[1] / h[1]) ** 2 < inside
    c = min(h[0], h[2], h[1])
    over = max(abs(p[1]) - (h[1] - c), 0.0) / c
    return round_ + over * over < inside


# --- Model files

COMPONENT = {5120: ('b', 127), 5121: ('B', 255), 5122: ('h', 32767), 5123: ('H', 65535), 5125: ('I', 0), 5126: ('f', 0)}
COUNT = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}


def read_gltf(path):
    with open(path, 'rb') as f:
        data = f.read()
    blob = None
    if data[:4] == b'glTF':
        size = struct.unpack_from('<I', data, 12)[0]
        doc, rest = json.loads(data[20:20 + size]), 20 + size
        if rest + 8 <= len(data):
            blob = data[rest + 8:rest + 8 + struct.unpack_from('<I', data, rest)[0]]
    else:
        doc = json.loads(data)
    buffers = []
    for b in doc.get('buffers', []):
        uri = b.get('uri')
        if uri is None:
            buffers.append(blob)
        elif uri.startswith('data:'):
            buffers.append(base64.b64decode(uri.split(',', 1)[1]))
        else:
            folder = os.path.realpath(os.path.dirname(path))
            name = os.path.realpath(os.path.join(folder, urllib.parse.unquote(uri)))
            if not name.startswith(folder + os.sep):
                raise Bad('a buffer outside the model\'s folder')
            with open(name, 'rb') as f:
                buffers.append(f.read())

    def accessor(i):
        a = doc['accessors'][i]
        if 'sparse' in a or 'bufferView' not in a:
            raise Bad('sparse accessors')
        view = doc['bufferViews'][a['bufferView']]
        if 'EXT_meshopt_compression' in view.get('extensions', {}):
            raise Bad('meshopt compression')
        code, top = COMPONENT[a['componentType']]
        fmt = struct.Struct('<' + code * COUNT[a['type']])
        at, step = view.get('byteOffset', 0) + a.get('byteOffset', 0), view.get('byteStride') or fmt.size
        buffer = buffers[view['buffer']]
        rows = [fmt.unpack_from(buffer, at + k * step) for k in range(a['count'])]
        return [tuple(max(v / top, -1.0) for v in r) for r in rows] if a.get('normalized') and top else rows

    looks = []
    for i, m in enumerate(doc.get('materials', [])):
        textured = 'Texture"' in json.dumps(m)
        looks.append(Look(m.get('name') or f'slot {i}', 'none' if m.get('doubleSided') else 'back', textured,
                          m.get('alphaMode', 'OPAQUE') == 'OPAQUE'))
    plain, faces = Look('no material'), []

    def node(i, axes, origin):
        n = doc['nodes'][i]
        if 'skin' in n:
            raise Bad('a skinned mesh')
        if 'matrix' in n:
            m = n['matrix']
            own, at = (tuple(m[0:3]), tuple(m[4:7]), tuple(m[8:11])), tuple(m[12:15])
        else:
            s = n.get('scale', (1, 1, 1))
            own = tuple(tuple(v * s[k] for v in c) for k, c in enumerate(axes_quat(n.get('rotation', (0, 0, 0, 1)))))
            at = tuple(n.get('translation', (0, 0, 0)))
        origin = place(axes, origin, at)
        axes = tuple(place(axes, (0, 0, 0), c) for c in own)
        mirrored = dot(cross(axes[0], axes[1]), axes[2]) < 0
        for prim in doc['meshes'][n['mesh']]['primitives'] if 'mesh' in n else ():
            mode = prim.get('mode', 4)
            if mode < 4:
                continue                    # points and lines
            if 'KHR_draco_mesh_compression' in prim.get('extensions', {}):
                raise Bad('draco compression')
            points = [place(axes, origin, p) for p in accessor(prim['attributes']['POSITION'])]
            ids = [r[0] for r in accessor(prim['indices'])] if 'indices' in prim else range(len(points))
            if mode == 4:
                tris = [(ids[k], ids[k + 1], ids[k + 2]) for k in range(0, len(ids) - 2, 3)]
            elif mode == 5:
                tris = [(ids[k + k % 2], ids[k + 1 - k % 2], ids[k + 2]) for k in range(len(ids) - 2)]
            else:
                tris = [(ids[0], ids[k], ids[k + 1]) for k in range(1, len(ids) - 1)]
            slot = prim.get('material', -1)
            look = looks[slot] if slot >= 0 else plain
            for a, b, c in tris:
                faces.append(((points[a], points[c], points[b]) if mirrored else (points[a], points[b], points[c]),
                              slot, look))
        for child in n.get('children', ()):
            node(child, axes, origin)

    scenes = doc.get('scenes')
    for i in scenes[doc.get('scene', 0)].get('nodes', ()) if scenes else range(len(doc.get('nodes', ()))):
        node(i, WORLD, (0.0, 0.0, 0.0))
    return faces


def read_model(path):
    if os.path.splitext(path)[1].lower() not in ('.glb', '.gltf'):
        raise Bad('only .glb and .gltf files are read')
    try:
        return read_gltf(path)
    except (OSError, ValueError, KeyError, IndexError, TypeError, struct.error) as e:
        raise Bad(f'{type(e).__name__}: {e}') from e


# --- The scene

class Obj:
    """One box, shape or model instance. `faces()` are its polygons: (points, normal, distance along the
    normal, centre, radius, look, bounds)."""
    __slots__ = ('kind', 'line', 'look', 'key', 'box', 'size', 'axes', 'center', 'data', 'cache')

    def label(self):
        return f'line {self.line} ' + (f'"{self.look.name}"' if self.kind != 'model' else f'({self.data["path"]})')

    def holds(self, p):
        if self.kind == 'model' or not self.look.solid:
            return False
        if self.axes is WORLD and self.kind == 'box':
            return True                     # (the caller tested the bounds)
        v = sub(p, self.center)
        q = (dot(v, self.axes[0]), dot(v, self.axes[1]), dot(v, self.axes[2]))
        return shape_holds('cube' if self.kind == 'box' else self.kind, self.size, q)

    def faces(self):
        if self.cache is None:
            out = []
            if self.kind == 'model':
                s, own = self.size, self.data['faces']
                flip = s[0] * s[1] * s[2] < 0
                for points, slot, look in own:
                    points = [place(self.axes, self.center, (p[0] * s[0], p[1] * s[1], p[2] * s[2])) for p in points]
                    look = self.data['slots'].get(slot, self.data['all'] or look)
                    polygon(out, points[::-1] if flip else points, look)
                self.cache = out            # (kept: few, and dear to make again)
                return out
            elif self.kind == 'box' and self.axes is WORLD:
                lo, hi = self.box
                for f in CUBE:
                    polygon(out, [tuple(hi[i] if p[i] > 0 else lo[i] for i in range(3)) for p in f], self.look)
            else:
                for f in shape_faces('cube' if self.kind == 'box' else self.kind, self.size):
                    polygon(out, [place(self.axes, self.center, p) for p in f], self.look)
            keep(self, out)
        return self.cache


# Boxes and shapes whose faces are cached. All of them together would take several GB on a large map
# (in every process), and they are quick to make again: past the budget the cache is emptied.
CACHED, CACHED_FACES = [], [0]


def keep(o, faces):
    if CACHED_FACES[0] + len(faces) > CACHE_FACES:
        for x in CACHED:
            x.cache = None
        CACHED.clear()
        CACHED_FACES[0] = 0
    o.cache = faces
    CACHED.append(o)
    CACHED_FACES[0] += len(faces)


def polygon(out, points, look):
    n = (0.0, 0.0, 0.0)
    for i in range(1, len(points) - 1):
        c = cross(sub(points[i], points[0]), sub(points[i + 1], points[0]))
        n = (n[0] + c[0], n[1] + c[1], n[2] + c[2])
    length = math.sqrt(dot(n, n))
    if length < 1e-12:
        return                              # no area
    n = (n[0] / length, n[1] / length, n[2] / length)
    if look.cull == 'front':
        n, points = (-n[0], -n[1], -n[2]), points[::-1]
    k = 1.0 / len(points)
    c = (sum(p[0] for p in points) * k, sum(p[1] for p in points) * k, sum(p[2] for p in points) * k)
    r = math.sqrt(max(dot(v, v) for v in (sub(p, c) for p in points)))
    out.append((points, n, dot(n, c), c, r, look, bounds_of(points)))


def floats(text):
    return tuple(float.fromhex(v) for v in text.split())


class Dump:
    """A --dump-scene file. Its tables (materials, model files) are read at once, its objects (hundreds of
    thousands of lines) only as far as a step needs them."""
    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
            first = [m.readline().decode('utf-8', 'replace') for _ in range(2)]
            if first[0].split()[:1] != ['monolith-scene-dump'] or 'diff' in first[0].split():
                raise Bad(f'{path}: not a --dump-scene file')
            found = re.match(r'map "(.*)" format', first[1])
            if not found:
                raise Bad(f'{path}: no map in its second line')
            self.map_path, self.names, self.files = found[1], {}, {}
            for t in self.table(m, b'material '):
                g = re.match(r'material (\d+) "(.*?)" line', t)
                self.names[g[1]] = g[2]
            for t in self.table(m, b'modelfile '):
                g = re.match(r'modelfile (\d+) "(.*?)" loaded.* bounds((?: \S+){6})', t)
                b = floats(g[3])
                self.files[int(g[1])] = {'path': g[2], 'bounds': (b[:3], b[3:]), 'faces': None, 'error': None}

    @staticmethod
    def table(m, word):
        at = m.find(b'\n' + word)
        while at >= 0:
            end = m.find(b'\n', at + 1)
            end = len(m) if end < 0 else end
            yield m[at + 1:end].decode('utf-8', 'replace')
            at = m.find(b'\n' + word, end)

    def objects(self):
        """The lines of the boxes, shapes and models, in the file's order, in lists."""
        with open(self.path, encoding='utf-8', errors='replace') as f:
            while True:
                text = f.read(CHUNK)
                if not text:
                    return
                yield [t for t in (text + f.readline()).split('\n') if t.startswith(('box ', 'shape ', 'model '))]

    def tail(self, t):
        tail = TAIL.search(t)
        if not tail:
            raise Bad(f'{self.path}: a line this can\'t read: {t[:200]}')
        return tail

    def key(self, t):
        """What makes a box or shape the same object in two dumps, as text: all of its geometry and its material's
        name; not its index, map line, group or pivot. (Each number has one spelling (%a), but for zero's sign.)"""
        head, _, rest = t.partition(' line ')
        rest = rest.partition(' material ')[2]
        name, turn = self.names.get(rest), ''
        if name is None:            # (more than the material's number follows, or it is no number)
            tail = self.tail(t)
            turn = TURN.match(t, tail.end() + 1)
            name, turn = self.names.get(tail[3], '-'), turn[0] if turn else ''
        key = f"{head.split(' ', 2)[2]} {turn}|{name}"
        return unsigned_zeros(key) if '-0x0p+0' in key else key


def unsigned_zeros(key):
    """-0 as 0, but in a rotation (compared as it is written)."""
    key, bar, name = key.partition('|')
    out, kept = [], 0
    for w in key.split(' '):
        out.append('0x0p+0' if w == '-0x0p+0' and not kept else w)
        kept = 3 if w == 'rot' else max(kept - 1, 0)
    return ' '.join(out) + bar + name


def model_key(t, D):
    """The same for a model: (its file, its transform and bounds, material, slots), and the parts parsed."""
    g = re.search(rf' scale{HEX3} translation{HEX3} rotation((?: \S+){{4}}) bounds((?: \S+){{6}})', t)
    slots = {a: b for a, b in re.findall(r'(-?\d+)=(-?\d+)', t[t.index(' slots '):].split('  #')[0])}
    F = D.files[int(re.match(r'model \d+ file (\d+)', t)[1])]
    name = D.names.get(D.tail(t)[3], '-')
    return (F['path'], g[0], name, tuple(sorted((int(k), D.names.get(v)) for k, v in slots.items()))), g, slots, F


def make(t, D, looks):
    """The object of a line."""
    o, tail = Obj(), D.tail(t)
    o.kind, o.line, o.cache, o.data, o.axes, o.key = t.split(' ', 1)[0], tail[1], None, None, WORLD, None
    name = D.names.get(tail[3], '-')
    o.look = looks.get(name) or Look(name)
    if o.kind == 'model':
        o.key, g, slots, F = model_key(t, D)
        o.size, o.center, o.axes = floats(g[1]), floats(g[2]), axes_quat(floats(g[3]))
        b = floats(g[4])
        o.box = (b[:3], b[3:])
        o.data = {'path': F['path'], 'file': F, 'faces': (),
                  'slots': {int(k): looks[D.names[v]] for k, v in slots.items() if v in D.names},
                  'all': o.look if int(tail[3]) >= 0 else None}         # (the line's material: every other slot)
        return o
    turn = TURN.match(t, tail.end() + 1)
    turn = turn and (turn[1], turn[2], turn[3])
    if o.kind == 'shape':
        o.kind = t.split(' ', 3)[2]
        b = floats(re.search(r' bounds((?: \S+){6})', t)[1])
        g, c, s = (re.search(rf' {w}{HEX3}', t) for w in ('rot', 'center', 'size'))
        turn = (g and g[1], c[1], s[1])
    else:
        b = floats(t[:tail.start()].split(' ', 2)[2])
    o.box = (tuple(map(min, b[:3], b[3:])), tuple(map(max, b[:3], b[3:])))
    if turn:
        o.axes = axes_ypr(floats(turn[0])) if turn[0] else WORLD
        o.center, o.size = floats(turn[1]), floats(turn[2])
    else:           # (a box as it is: nothing asks for more than its bounds)
        o.center = o.size = None
    return o


class Region:
    """Where something is to be checked, seen from above: every object of the dump that touches one of the boxes
    is in `has` (and some that only come near)."""
    def __init__(self, boxes):
        self.lo = [min(b[0][a] for b in boxes) for a in range(3)]
        self.hi = [max(b[1][a] for b in boxes) for a in range(3)]
        x0, z0, x1, z1 = self.lo[0], self.lo[2], self.hi[0], self.hi[2]
        self.cell = max(REGION_CELL, (x1 - x0) / REGION_CELLS, (z1 - z0) / REGION_CELLS)
        self.nx, self.nz = self.at(x1, x0) + 1, self.at(z1, z0) + 1
        steps = [[0] * (self.nx + 2) for _ in range(self.nz + 2)]
        for lo, hi in boxes:
            i0, i1, k0, k1 = self.at(lo[0], x0), self.at(hi[0], x0) + 1, self.at(lo[2], z0), self.at(hi[2], z0) + 1
            steps[k0][i0] += 1
            steps[k0][i1] -= 1
            steps[k1][i0] -= 1
            steps[k1][i1] += 1
        # sums[k][i]: how many of the cells before row k and column i have a box
        self.sums, cover = [[0] * (self.nx + 1)], [0] * (self.nx + 2)
        for k in range(self.nz):
            cover = [a + b for a, b in zip(cover, steps[k])]
            used = [1 if n > 0 else 0 for n in itertools.accumulate(cover)]
            row = [0, *itertools.accumulate(used[:self.nx])]
            self.sums.append([a + b for a, b in zip(self.sums[-1], row)])

    def at(self, v, start):
        return math.floor((v - start) / self.cell)

    def has(self, t):
        """Does the object of this line touch a box, or come near one?"""
        number = float.fromhex
        box = t.partition(' line ')[0] if t[0] != 'm' else ' '.join(t[t.index(' bounds ') + 1:].split(' ', 7)[1:7])
        x0, y0, z0, x1, y1, z1 = box.rsplit(' ', 6)[-6:]
        x0, x1 = number(x0), number(x1)
        if x0 > x1:
            x0, x1 = x1, x0
        if x0 > self.hi[0] or x1 < self.lo[0]:
            return False
        z0, z1 = number(z0), number(z1)
        if z0 > z1:
            z0, z1 = z1, z0
        if z0 > self.hi[2] or z1 < self.lo[2]:
            return False
        y0, y1 = number(y0), number(y1)
        if min(y0, y1) > self.hi[1] or max(y0, y1) < self.lo[1]:
            return False
        i0, i1 = max(self.at(x0, self.lo[0]), 0), min(self.at(x1, self.lo[0]) + 1, self.nx)
        k0, k1 = max(self.at(z0, self.lo[2]), 0), min(self.at(z1, self.lo[2]) + 1, self.nz)
        low, high = self.sums[k0], self.sums[k1]
        return high[i1] - high[i0] - low[i1] + low[i0] > 0


def grown(box, by):
    return tuple(v - by for v in box[0]), tuple(v + by for v in box[1])


def reach(box, gap):
    """The part of the scene that can decide about an object's surfaces: its neighbours, and what buries a spot in
    front of them. (Amply: the spot is at most gap + FRONT away from the object's faces, and those are within
    `verify`'s tolerances of the bounds in the dump.)"""
    size, far = max(sub(box[1], box[0])), max(map(abs, box[0] + box[1]))
    return grown(box, 2 * gap + 0.1 + 2e-3 * size + 2e-5 * far)


def changed(after, before):
    """The numbers (in the file's order) of the after dump's objects that the before dump doesn't have, and their
    lines."""
    old = set()
    for lines in before.objects():
        old.update([before.key(t) if t[0] != 'm' else model_key(t, before)[0] for t in lines])
    new, n = {}, 0
    for lines in after.objects():
        for t in lines:
            if (after.key(t) if t[0] != 'm' else model_key(t, after)[0]) not in old:
                new[n] = t
            n += 1
    return new, n


def select(after, boxes, keep):
    """The objects of the dump that touch one of the boxes (and some near them), and those numbered in keep:
    {number: line}, and how many objects there are."""
    region, out, n = Region(boxes), {}, 0
    for lines in after.objects():
        for t in lines:
            if region.has(t) or n in keep:
                out[n] = t
            n += 1
    return out, n


def shared(a, b):
    """The box where two boxes meet (turned the right way where they only come near)."""
    lo, hi = tuple(map(max, a[0], b[0])), tuple(map(min, a[1], b[1]))
    return tuple(map(min, lo, hi)), tuple(map(max, lo, hi))


def read_map_looks(after, package):
    map_path = os.path.join(package, os.path.basename(after.map_path)) if package else after.map_path
    root = os.path.dirname(map_path)
    if map_path.endswith('.mapb'):
        map_path = map_path[:-1]
    try:
        looks = read_looks(map_path)
    except OSError as e:
        raise Bad(f'the map text of the dump can\'t be read ({e}): run from the repo root or give --package')
    for name in after.names.values():
        looks.setdefault(name, Look(name))
    return looks, root


def verify(o, root):
    """Reads a model's file; why the object can't be checked (its geometry is not the dump's), or None."""
    if o.kind == 'model':
        F = o.data['file']
        if F['faces'] is None and F['error'] is None:
            try:
                F['faces'] = read_model(os.path.join(root, F['path']))
                b = F['bounds']
                got = bounds_of([p for f in F['faces'] for p in f[0]]) if F['faces'] else b
                if differs(got, b, 1e-4 + 1e-3 * max(sub(b[1], b[0]))):
                    F['error'] = 'its triangles read here don\'t fill the bounds the runtime loaded'
            except Bad as e:
                F['error'] = str(e)
        if F['error']:
            return F['error']
        o.data['faces'] = F['faces']
        # (the bounds are those of the file's turned box, so the triangles only have to lie inside)
        got = bounds_of([p for f in o.faces() for p in f[0]]) if o.faces() else o.box
        slack = 1e-3 + 1e-3 * max(sub(o.box[1], o.box[0]))
        outside = any(got[0][i] < o.box[0][i] - slack or got[1][i] > o.box[1][i] + slack for i in range(3))
        return 'placed outside the bounds in the dump' if outside else None
    if o.axes is WORLD and o.kind == 'box':
        return None
    h = [v * 0.5 for v in o.size]
    low = -h[1] - (0.01 if o.kind == 'plane' else 0.0)      # (a plane's collider is 1 cm thick, below it)
    got = bounds_of([place(o.axes, o.center, (x, y, z)) for x in (-h[0], h[0]) for y in (low, h[1]) for z in (-h[2], h[2])])
    if differs(got, o.box, 1e-3 + 1e-5 * max(map(abs, o.box[0] + o.box[1]))):
        return 'turned otherwise than the bounds in the dump'
    if o.kind not in PIECES and o.kind not in ('box', 'capsule'):
        return f'unknown shape kind "{o.kind}"'
    return None


class Grid:
    """Objects by the cells their bounds touch; the ones in very many cells are in every answer."""
    def __init__(self, objects):
        self.cells, self.big = {}, []
        for i, o in enumerate(objects):
            r = self.ranges(o.box, 0.0)
            if len(r[0]) * len(r[1]) * len(r[2]) > BIG:
                self.big.append(i)
                continue
            for x in r[0]:
                for y in r[1]:
                    for z in r[2]:
                        self.cells.setdefault((x, y, z), []).append(i)

    @staticmethod
    def ranges(b, grow):
        return [range(math.floor((b[0][a] - grow) / CELL), math.floor((b[1][a] + grow) / CELL) + 1) for a in range(3)]

    def near(self, box, grow, objects):
        r = self.ranges(box, grow)
        if len(r[0]) * len(r[1]) * len(r[2]) > len(self.cells):
            ids = set(range(len(objects)))
        else:
            ids = set(self.big)
            for x in r[0]:
                for y in r[1]:
                    for z in r[2]:
                        ids.update(self.cells.get((x, y, z), ()))
        # (`touch`, written out: this is asked hundreds of times per object)
        (x0, y0, z0), (x1, y1, z1) = box
        x1, y1, z1, out = x1 + grow, y1 + grow, z1 + grow, []
        for i in ids:
            lo, hi = objects[i].box
            if (lo[0] <= x1 and x0 <= hi[0] + grow and lo[2] <= z1 and z0 <= hi[2] + grow and
                    lo[1] <= y1 and y0 <= hi[1] + grow):
                out.append(i)
        return out


def touch(a, b, grow):
    return (a[0][0] <= b[1][0] + grow and b[0][0] <= a[1][0] + grow and a[0][1] <= b[1][1] + grow and
            b[0][1] <= a[1][1] + grow and a[0][2] <= b[1][2] + grow and b[0][2] <= a[1][2] + grow)


# --- The test of two objects

def clip(points, n, d):
    """The part of a convex polygon where dot(n, p) <= d."""
    out, last = [], points[-1]
    was = dot(n, last) - d
    for p in points:
        now = dot(n, p) - d
        if (now < 0 < was) or (was < 0 < now):
            t = was / (was - now)
            out.append((last[0] + (p[0] - last[0]) * t, last[1] + (p[1] - last[1]) * t, last[2] + (p[2] - last[2]) * t))
        if now <= 0:
            out.append(p)
        last, was = p, now
    return out


def overlap(A, B, gap):
    """Where B's polygon lies over A's, no farther than gap from it: (points, area, smallest distance)."""
    pa, na, da = A[0], A[1], A[2]
    c = dot(na, B[1])
    if -COS_MAX < c < COS_MAX:
        return None
    if abs(dot(na, B[3]) - da) > gap + B[4] * math.sqrt(max(1 - c * c, 0.0)):
        return None
    part = B[0]
    for i in range(len(pa)):
        edge = cross(sub(pa[i], pa[i - 1]), na)         # (points out of A: counter-clockwise about na)
        length = math.sqrt(dot(edge, edge))
        if length < 1e-9:
            continue
        edge = (edge[0] / length, edge[1] / length, edge[2] / length)
        part = clip(part, edge, dot(edge, pa[i]))
        if len(part) < 3:
            return None
    part = clip(part, na, da + gap)
    part = clip(part, (-na[0], -na[1], -na[2]), -da + gap) if len(part) > 2 else part
    if len(part) < 3:
        return None
    n, around = (0.0, 0.0, 0.0), 0.0
    for i in range(len(part)):
        e = sub(part[i], part[i - 1])
        around += math.sqrt(dot(e, e))
        if i > 1:
            v = cross(sub(part[i - 1], part[0]), sub(part[i], part[0]))
            n = (n[0] + v[0], n[1] + v[1], n[2] + v[2])
    area = 0.5 * math.sqrt(dot(n, n))
    if area < MIN_WIDTH * 0.5 * around:
        return None
    off = [dot(na, p) - da for p in part]
    return part, area, 0.0 if min(off) < 0 < max(off) else min(map(abs, off)), max(map(abs, off))


def clip_box(points, box):
    """The part of a convex polygon inside a box, or None."""
    for a in range(3):
        n = WORLD[a]
        for n, d in ((n, box[1][a]), ((-n[0], -n[1], -n[2]), -box[0][a])):
            points = clip(points, n, d)
            if not points:
                return None
    return points


def spots(points):
    """Points spread over a convex polygon."""
    k = 1.0 / len(points)
    c = (sum(p[0] for p in points) * k, sum(p[1] for p in points) * k, sum(p[2] for p in points) * k)
    yield c
    step = max(1, len(points) // 8)
    for t in (0.9, 0.5):
        for i in range(0, len(points), step):
            p, q = points[i], points[i - 1]
            for e in (p, ((p[0] + q[0]) / 2, (p[1] + q[1]) / 2, (p[2] + q[2]) / 2)):
                yield (c[0] + (e[0] - c[0]) * t, c[1] + (e[1] - c[1]) * t, c[2] + (e[2] - c[2]) * t)


class Check:
    def __init__(self, objects, gap):
        self.objects, self.gap, self.grid = objects, gap + ROUND, Grid(objects)

    def buried(self, p):
        cell = self.grid.cells.get((math.floor(p[0] / CELL), math.floor(p[1] / CELL), math.floor(p[2] / CELL)), ())
        for ids in (cell, self.grid.big):
            for i in ids:
                o = self.objects[i]
                lo, hi = o.box
                # (a point on the seam of two boxes is inside both: else a spot they cover would count as open)
                if (lo[0] - ROUND <= p[0] <= hi[0] + ROUND and lo[1] - ROUND <= p[1] <= hi[1] + ROUND and
                        lo[2] - ROUND <= p[2] <= hi[2] + ROUND and o.holds(p)):
                    return True
        return False

    def visible(self, A, B, part):
        """A spot of the overlap that is open on a side both surfaces are seen from."""
        na, da = A[1], A[2]
        same = dot(na, B[1]) > 0
        two_a, two_b = A[5].cull == 'none', B[5].cull == 'none'
        sides = [s for s in (1.0, -1.0) if (s > 0 or two_a) and ((s > 0) == same or two_b)]
        for s in sides:
            n = (na[0] * s, na[1] * s, na[2] * s)
            for p in spots(part):
                behind = da * s - dot(n, p)             # A's surface in front of B's here
                if not self.buried(along(p, n, max(behind, 0.0) + FRONT)):
                    return p
        return None

    def pair(self, a, b, gap, within=False, areas=None):
        """The fights of objects a and b (within: of a model with itself): {(look, look): row}. areas: only
        those with an overlap that touches one of these boxes (the row is that of all their overlaps)."""
        touching = set()
        found = {}
        fa, fb = a.faces(), b.faces()
        if not within and len(fa) > 8:
            fa = [A for A in fa if touch(A[6], b.box, gap)]
        if not within and len(fb) > 8:
            fb = [B for B in fb if touch(B[6], a.box, gap)]
        index = None
        if len(fa) * len(fb) > 4096:                    # (two models: look the triangles up in a grid of their own)
            cell = max(2.0 * sum(B[4] for B in fb) / len(fb), gap, 1e-4)
            index = {}
            for k, B in enumerate(fb):
                for at in self.cells(B[6], cell, 0.0):
                    index.setdefault(at, []).append(k)
            used = [(min(at[x] for at in index), max(at[x] for at in index)) for x in range(3)] if index else None
        for i, A in enumerate(fa):
            if index is None:
                near = range(len(fb))
            else:
                near = {k for at in self.cells(A[6], cell, gap, used) for k in index.get(at, ())}
            for k in near:
                B = fb[k]
                if (within and k <= i) or not touch(A[6], B[6], gap):
                    continue
                same = dot(A[1], B[1]) > 0
                if not same and A[5].cull != 'none' and B[5].cull != 'none':
                    continue
                hit = overlap(A, B, gap)
                if not hit:
                    continue
                part, area, distance, farthest = hit
                if A[5] is B[5] and not A[5].textured and farthest < SAME_PLANE:
                    continue
                names = (A[5].name, B[5].name)
                spot = None
                if areas:                               # (asked there first: the spots of a large overlap may miss it)
                    inside = [p for p in (clip_box(part, box) for box in areas) if p]
                    spot = next(filter(None, (self.visible(A, B, p) for p in inside)), None)
                spot = spot or self.visible(A, B, part) # (each overlap: a buried one adds no gap or area)
                if areas and spot and inside:
                    touching.add(names)
                row = found.get(names)
                if spot and row:
                    row[0], row[1] = min(row[0], distance), row[1] + area
                elif spot:
                    found[names] = [distance, area, A[1], spot]
        return {k: r for k, r in found.items() if r[1] >= MIN_AREA and (not areas or k in touching)}

    @staticmethod
    def cells(box, cell, grow, within=None):
        """The cells a box touches, one by one; within: only those in these (first, last) per axis."""
        r = [(math.floor((box[0][a] - grow) / cell), math.floor((box[1][a] + grow) / cell)) for a in range(3)]
        if within:          # (a large face over a finely divided model touches millions of empty cells)
            r = [(max(r[a][0], within[a][0]), min(r[a][1], within[a][1])) for a in range(3)]
        return itertools.product(*(range(first, last + 1) for first, last in r))


# --- Work, in processes when there is much of it (they share the scene: fork)

STATE = {}


def work(ids):
    """The fights of these objects: with every neighbour, or (an object that is only in an area) with those that
    are in an area too, there."""
    check, new, seeds, skip, out = STATE['check'], STATE['new'], STATE['seeds'], STATE['skip'], []
    for i in ids:
        a, changed_one = check.objects[i], i in new
        areas = None if changed_one else STATE['areas']
        for k in check.grid.near(a.box, check.gap, check.objects):
            if k == i or k in skip or (k < i and k in new if changed_one else k < i or k not in seeds):
                continue                    # (a pair of two of the same kind: once; of both kinds: from the new one)
            b = check.objects[k]
            for names, row in check.pair(a, b, check.gap, areas=areas).items():
                out.append((a.label(), b.label(), names, row))
    return out


def work_within(i):
    a = STATE['check'].objects[i]
    return [(a.label(), 'itself', names, row)
            for names, row in STATE['check'].pair(a, a, min(SELF_GAP, STATE['check'].gap), True).items()]


def meminfo_mb(path, field):
    """A "Field:  n kB" line of a /proc file in MB, or None."""
    try:
        with open(path) as f:
            for line in f:
                if line.startswith(field + ':'):
                    return int(line.split()[1]) // 1024
    except (OSError, ValueError, IndexError):
        pass
    return None


def workers(asked):
    """How many worker processes to start now, with the scene loaded. A forked worker can end up with
    a copy of all of it (Python writes to every object it reads: the reference counts)."""
    jobs = min(asked or os.cpu_count() or 1, JOBS_MAX)
    free, scene = meminfo_mb('/proc/meminfo', 'MemAvailable'), meminfo_mb('/proc/self/status', 'VmRSS')
    if free is None or scene is None:
        jobs = min(jobs, JOBS_UNKNOWN)
    else:
        jobs = min(jobs, (free - RESERVE_MB) // (scene + WORKER_MB))
    jobs = max(jobs, 1)
    if asked > jobs:
        why = f'at most {JOBS_MAX}' if jobs == JOBS_MAX else 'the available memory'
        print(f'check_zfight: --jobs {asked} lowered to {jobs} ({why})', file=sys.stderr)
    return jobs


def wait_turn(kind):
    """One large run of a kind ('' the whole map, '-near' a change or an area) at a time: each takes GB or hundreds
    of MB. Returns the locked file, which must stay open; the kernel releases the lock when the process ends,
    however it ends."""
    if not fcntl:
        return None
    # (a fixed path: TMPDIR and XDG_RUNTIME_DIR differ between sessions)
    name = f'/tmp/monolith-check_zfight{kind}-{os.getuid()}.lock'
    try:
        lock = os.fdopen(os.open(name, os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600), 'r+')
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print('check_zfight: waiting for another large run to end', file=sys.stderr, flush=True)
            fcntl.flock(lock, fcntl.LOCK_EX)
    except OSError as e:
        print(f'check_zfight: no lock ({e}): running beside other runs', file=sys.stderr)
        return None
    return lock


def direction(n):
    k = max(range(3), key=lambda i: abs(n[i]))
    if abs(n[k]) > 0.9999:
        return ('+' if n[k] > 0 else '-') + 'xyz'[k]
    return 'towards ' + ' '.join(f'{v:.2f}' for v in n)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('after')
    ap.add_argument('--before')
    ap.add_argument('--area', type=float, nargs=6, action='append', default=[], metavar=('X0', 'Y0', 'Z0', 'X1', 'Y1', 'Z1'))
    ap.add_argument('--gap', type=float, default=0.02)
    ap.add_argument('--package')
    ap.add_argument('--jobs', type=int, default=0)
    o = ap.parse_args()
    if not (0 <= o.gap <= 1):
        raise Bad('--gap: 0 to 1 m')

    areas = [grown((tuple(map(min, a[:3], a[3:])), tuple(map(max, a[:3], a[3:]))), o.gap + ROUND) for a in o.area]
    if not all(math.isfinite(v) for box in areas for v in box[0] + box[1]):
        raise Bad('--area: six numbers in metres')

    gc.disable()            # (nothing here makes cycles, and it would look at millions of objects again and again)
    near_only = bool(o.before or areas)
    large = sum(os.path.getsize(p) for p in (o.after, o.before) if p and os.path.exists(p)) > LARGE_BYTES
    turn = wait_turn('-near' if near_only else '') if large else None      # (held until this returns)
    after = Dump(o.after)
    looks, root = read_map_looks(after, o.package)
    lines, total, new, seeds = None, 0, set(), set()        # numbers in the dump; seeds: in an area
    if o.before:
        lines, total = changed(after, Dump(o.before))
        new = set(lines)
    if areas:
        lines, total = select(after, [grown(box, 0.5) for box in areas], new)
    if near_only:           # what decides about them: all that is near
        made = {n: make(t, after, looks) for n, t in lines.items()}
        seeds = {n for n, x in made.items() if n not in new and any(touch(reach(x.box, 0.0), box, 0.0) for box in areas)}
        boxes = [reach(made[n].box, o.gap) for n in new]
        among = [made[n] for n in sorted(seeds)]
        grid = Grid(among)
        for x in among:        # (only where it meets others of the area, not all along a large floor)
            boxes += [reach(shared(x.box, among[k].box), o.gap) for k in grid.near(x.box, o.gap + ROUND, among)
                      if among[k] is not x or x.kind == 'model']
        lines = select(after, boxes, new | seeds)[0] if boxes else lines
        if large and len(lines) > MANY:
            turn = None                             # (ends that lock: the short runs go on)
            turn = wait_turn('')
        numbers = sorted(lines)
        objects = [made.get(n) or make(lines[n], after, looks) for n in numbers]
        at = {n: i for i, n in enumerate(numbers)}
        new, seeds = {at[n] for n in new}, {at[n] for n in seeds}
    else:
        objects = [make(t, after, looks) for part in after.objects() for t in part]
        total = len(objects)
        new = set(range(total))
    del lines
    check = Check(objects, o.gap)
    todo = sorted(new | seeds)

    # Only what these objects touch is read and compared with the dump
    around = set(todo)
    if near_only:
        for i in todo:
            around.update(k for k in check.grid.near(objects[i].box, check.gap, objects) if i in new or k in seeds)
    unchecked, skip = {}, set()
    for i in sorted(around):
        why = verify(objects[i], root)
        if why:
            skip.add(i)
            unchecked.setdefault((objects[i].label(), why), []).append(i)

    once = {}
    for i in todo:
        if objects[i].kind == 'model' and i not in skip:
            once.setdefault((objects[i].key[0], tuple(round(abs(v), 4) for v in objects[i].size), objects[i].key[2:]), i)
    STATE.update(check=check, new=new, seeds=seeds, areas=areas, skip=skip)
    # (neighbours together: `faces` then finds most of them in its cache)
    can = sorted((i for i in todo if i not in skip), key=lambda i: [math.floor(v / BLOCK) for v in objects[i].box[0]])
    jobs = workers(o.jobs)
    if len(can) + 200 * len(once) > 2000 and jobs > 1 and 'fork' in multiprocessing.get_all_start_methods():
        gc.freeze()         # (the workers' garbage collector would write to, and so copy, every object)
        with multiprocessing.get_context('fork').Pool(jobs) as pool:
            inside = pool.map_async(work_within, once.values(), 1)
            rows = [r for part in pool.imap_unordered(work, [can[k:k + 200] for k in range(0, len(can), 200)]) for r in part]
            rows += [r for part in inside.get() for r in part]
    else:
        rows = work(can) + [r for i in once.values() for r in work_within(i)]

    found = {}
    for a, b, names, (distance, area, n, spot) in rows:
        if b != 'itself' and b < a:
            a, b, names = b, a, names[::-1]
        row = found.setdefault((a, b, names), [distance, 0.0, 0, n, spot])
        row[2] += 1
        row[0], row[1] = min(row[0], distance), max(row[1], area)
        if (spot, n) < (row[4], row[3]):                # (the same report whatever order the processes end in)
            row[3], row[4] = n, spot
    for (a, b, names), (gap, area, count, n, p) in sorted(found.items(), key=lambda e: (round(e[1][0], 4), -e[1][1], e[0])):
        far = 'at every distance' if gap < SAME_PLANE else f'from about {math.sqrt(gap * 168000):.0f} m'
        what = '' if 'models/' not in a + b and '(' not in a + b else f' [{names[0]} / {names[1]}]'
        print(f'{a} / {b}{what}: {direction(n)}, {gap * 1000:.1f} mm apart, fights {far}, {area:.4f} m2, {count}x, '
              f'at {p[0]:.3f} {p[1]:.3f} {p[2]:.3f}')
    for (label, why), ids in unchecked.items():
        print(f'NOT CHECKED: {label}, {len(ids)}x: {why}')
    kinds = {}
    for i in todo:
        k = objects[i]
        k = 'models' if k.kind == 'model' else 'shapes' if k.kind != 'box' else 'boxes' if k.axes is WORLD else 'turned boxes'
        kinds[k] = kinds.get(k, 0) + 1
    print(f'check_zfight: {len(found)} pairs of lines; checked {len(todo)} of {total} objects'
          + (' (' + ', '.join(f'{n} {k}' for k, n in sorted(kinds.items())) + ')' if kinds else '')
          + (f'; {sum(map(len, unchecked.values()))} NOT CHECKED' if unchecked else ''))
    return 2 if unchecked else 1 if found else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (Bad, OSError, ValueError) as e:
        print(f'check_zfight: {e}', file=sys.stderr)
        sys.exit(2)
