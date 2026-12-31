"""make_assets.py: makes every texture of this package and models/fern.glb. Run: python3 -I gen/make_assets.py
Needs Pillow only. The same run gives the same files (fixed seeds). All of it is pixel art, 16 art pixels a metre
(the fern: 32); brick*.png hold each art pixel as 8 x 8 texels, so that they are large enough to be compressed and
can be filtered without blurring."""
import io, json, math, os, random, struct
from PIL import Image

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TEX = os.path.join(HERE, 'textures')

def shade(c, k):
    return tuple(max(0, min(255, round(v * k))) for v in c)

def save_face(im, name):
    """For a map shown once on a box face: the file's first row is the face's bottom one"""
    save(im.transpose(Image.FLIP_TOP_BOTTOM), name)

def save(im, name):
    im.save(os.path.join(TEX, name), optimize=True)

def noise_tile(w, h, seed, cell):
    """Smooth value noise 0..1 that wraps at the tile's edges"""
    r = random.Random(seed)
    gw, gh = w // cell, h // cell
    g = [[r.random() for _ in range(gw)] for _ in range(gh)]
    out = []
    for y in range(h):
        row = []
        for x in range(w):
            fx, fy = x / cell, y / cell
            ix, iy = int(fx), int(fy)
            tx, ty = fx - ix, fy - iy
            tx, ty = tx * tx * (3 - 2 * tx), ty * ty * (3 - 2 * ty)
            a = g[iy % gh][ix % gw] * (1 - tx) + g[iy % gh][(ix + 1) % gw] * tx
            b = g[(iy + 1) % gh][ix % gw] * (1 - tx) + g[(iy + 1) % gh][(ix + 1) % gw] * tx
            row.append(a * (1 - ty) + b * ty)
        out.append(row)
    return out

def grass():
    n, r = noise_tile(64, 64, 1, 16), random.Random(2)
    pal = [(74, 104, 50), (86, 118, 56), (98, 130, 62), (112, 144, 70)]
    im = Image.new('RGB', (64, 64))
    for y in range(64):
        for x in range(64):
            im.putpixel((x, y), pal[min(3, int((n[y][x] * 0.75 + r.random() * 0.25) * 4))])
    for _ in range(90):                                     # blades: two pixels, light over dark
        x, y = r.randrange(64), r.randrange(64)
        im.putpixel((x, y), (134, 164, 82))
        im.putpixel((x, (y + 1) % 64), (62, 90, 44))
    for _ in range(7):                                      # flowers
        im.putpixel((r.randrange(64), r.randrange(64)), r.choice([(232, 220, 150), (226, 226, 232)]))
    save(im, 'grass.png')

def paving():
    r = random.Random(3)
    im = Image.new('RGB', (64, 64), (92, 88, 82))
    for row in range(4):                                    # flags of 1 x 1.5 to 2.5 m, the rows shifted
        x, off = 0, [0, 10, 5, 15][row]
        for w in ([24, 40], [32, 32], [40, 24], [28, 36])[row]:
            base = shade((158, 150, 138), r.uniform(0.9, 1.08))
            for yy in range(15):
                for xx in range(w - 1):
                    k = 1.08 if yy == 0 or xx == 0 else 0.88 if yy == 14 or xx == w - 2 else 1.0
                    if r.random() < 0.08: k *= 0.93
                    im.putpixel(((x + xx + off) % 64, row * 16 + yy), shade(base, k))
            x += w
    save(im, 'paving.png')

def plaster():
    n, r = noise_tile(64, 64, 4, 16), random.Random(5)
    im = Image.new('RGB', (64, 64))
    for y in range(64):
        for x in range(64):
            k = 0.95 + 0.03 * int(n[y][x] * 4)
            if r.random() < 0.05: k -= 0.05
            im.putpixel((x, y), shade((206, 190, 162), k))
    save(im, 'plaster.png')

def wood():
    r = random.Random(6)
    im = Image.new('RGB', (32, 32))
    for x in range(32):
        plank = x // 8
        base = shade((142, 98, 60), [1.0, 0.9, 1.07, 0.95][plank])
        streak = r.uniform(0.94, 1.05)
        for y in range(32):
            k = 0.62 if x % 8 == 7 else streak
            if (y + plank * 11) % 32 == 0: k = 0.62
            if r.random() < 0.06: k *= 0.9
            im.putpixel((x, y), shade(base, k))
    save(im, 'wood.png')

def leaves():
    r = random.Random(7)
    im = Image.new('RGB', (32, 32), (52, 86, 40))
    for _ in range(110):                                    # small leaves: a light tip, a body, a shadow below
        x, y = r.randrange(32), r.randrange(32)
        c = r.choice([(78, 120, 52), (92, 138, 60), (68, 108, 48)])
        for dx, dy, k in ((0, 0, 1.18), (1, 0, 1), (0, 1, 1), (1, 1, 0.9), (1, 2, 0.7)):
            im.putpixel(((x + dx) % 32, (y + dy) % 32), shade(c, k))
    save(im, 'leaves.png')

def crate():
    r = random.Random(8)
    im = Image.new('RGB', (16, 16))
    for y in range(16):
        for x in range(16):
            edge = min(x, y, 15 - x, 15 - y)
            c = shade((168, 120, 70), 1 if x % 4 else 0.72)
            if edge < 2 or abs(x - y) < 2: c = shade((190, 142, 88), 1.05 if edge == 0 else 0.95)
            if edge == 2 or (abs(x - y) == 2 and edge > 1): c = shade((110, 74, 44), 1)
            im.putpixel((x, y), shade(c, r.uniform(0.95, 1.04)))
    save_face(im, 'crate.png')

def sail():
    r = random.Random(9)
    im = Image.new('RGB', (16, 56))
    for y in range(56):
        for x in range(16):
            c = (214, 202, 176) if (y // 7) % 2 else (176, 74, 58)
            if x in (0, 15) or y % 14 == 0: c = (112, 78, 50)
            im.putpixel((x, y), shade(c, r.uniform(0.95, 1.03)))
    save_face(im, 'sail.png')

def brick():
    """64 x 64 art pixels on 4 x 4 m: colour, normal and ORM maps, 512 px"""
    r, S = random.Random(10), 8
    col = Image.new('RGB', (64, 64), (120, 112, 104))
    nrm = Image.new('RGB', (64, 64), (128, 128, 255))
    orm = Image.new('RGB', (64, 64), (190, 242, 0))         # occlusion, roughness, metalness
    for row in range(8):                                    # stones 1 x 0.5 m, every second row shifted
        for i in range(4):
            x0, y0 = i * 16 + (row % 2) * 8, row * 8
            base = shade((166, 118, 94), r.uniform(0.8, 1.12))
            for yy in range(7):
                for xx in range(15):
                    p = ((x0 + xx) % 64, y0 + yy)
                    nx = -70 if xx == 0 else 70 if xx == 14 else 0
                    ny = 70 if yy == 0 else -70 if yy == 6 else 0
                    k = 0.9 if r.random() < 0.12 else 1.0
                    col.putpixel(p, shade(base, k))
                    nz = math.sqrt(max(0.0, 1 - (nx * nx + ny * ny) / 16129))
                    nrm.putpixel(p, (128 + nx, 128 + ny, round(128 + 127 * nz)))
                    orm.putpixel(p, (255, 190 if k == 1.0 else 225, 0))
    for im, name in ((col, 'brick.png'), (nrm, 'brick_n.png'), (orm, 'brick_orm.png')):
        save_face(im.resize((64 * S, 64 * S), Image.NEAREST), name)

FONT = {'P': ['1111.', '1...1', '1...1', '1111.', '1....', '1....', '1....'],
        'H': ['1...1', '1...1', '1...1', '11111', '1...1', '1...1', '1...1'],
        'O': ['.111.', '1...1', '1...1', '1...1', '1...1', '1...1', '.111.'],
        'N': ['1...1', '11..1', '11..1', '1.1.1', '1..11', '1..11', '1...1'],
        'E': ['11111', '1....', '1....', '1111.', '1....', '1....', '11111']}

def sign():
    """64 x 16 on 4 x 1 m: the board's colour, and what of it glows"""
    col, emi = Image.new('RGB', (64, 16), (34, 32, 44)), Image.new('RGB', (64, 16), (0, 0, 0))
    for x in range(64):
        for y in range(16):
            if x in (0, 63) or y in (0, 15): col.putpixel((x, y), (96, 70, 48))
    for i, ch in enumerate('PHONE'):
        for y, line in enumerate(FONT[ch]):
            for x, v in enumerate(line):
                if v == '1':
                    for dx in (0, 1):
                        p = (3 + i * 12 + x * 2 + dx, 4 + y)
                        c = (255, 176, 70) if i % 2 == 0 else (90, 220, 255)
                        col.putpixel(p, c); emi.putpixel(p, c)
    save_face(col, 'sign.png'); save_face(emi, 'sign_e.png')

def paint():
    """The paint atlas of "painted wood": a heart and an arrow, transparent where nothing is painted"""
    im = Image.new('RGBA', (32, 16), (0, 0, 0, 0))
    heart = ['.11...11.', '111111111', '111111111', '111111111', '.1111111.', '..11111..', '...111...', '....1....']
    arrow = ['.....1...', '.....11..', '11111111.', '111111111', '11111111.', '.....11..', '.....1...']
    for art, x0, c in ((heart, 3, (206, 52, 60, 255)), (arrow, 19, (240, 226, 190, 255))):
        for y, line in enumerate(art):
            for x, v in enumerate(line):
                if v == '1': im.putpixel((x0 + x, 4 + y), c)
    os.makedirs(os.path.join(TEX, 'paint'), exist_ok=True)
    save_face(im, 'paint/painted_wood.png')

def fern():
    """models/fern.glb: nine arching fronds, 54 triangles, one 16 x 32 cutout texture (alphaMode MASK)"""
    tex = Image.new('RGBA', (16, 32), (70, 112, 48, 0))
    for y in range(32):                                     # y 31: the root, y 0: the tip
        half = [1, 2, 3, 4, 5, 6, 7, 7, 7, 7, 7, 7, 6, 6, 6, 5, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 1, 1, 0, 0, 0, 0][y]
        for x in range(16):
            d = abs(x - 7.5) - 0.5                          # leaflets: every third row a gap, slanting to the tip
            if d < 1:
                tex.putpixel((x, y), (120, 132, 62, 255))
            elif d <= half and (y + int(d)) % 3 != 0:
                tex.putpixel((x, y), ((104, 156, 66) if (y + int(d)) % 3 == 1 else (72, 118, 50)) + (255,))
    buf = io.BytesIO(); tex.save(buf, 'PNG', optimize=True)
    pos, nor, uv, idx = [], [], [], []
    r = random.Random(11)
    for f in range(9):
        a = 2 * math.pi * f / 9 + r.uniform(-0.15, 0.15)
        out, side = (math.cos(a), math.sin(a)), (-math.sin(a), math.cos(a))
        reach, lift = r.uniform(0.55, 0.75), r.uniform(0.6, 0.95)
        base = len(pos)
        for s in range(4):
            t = s / 3
            d, h = 0.04 + reach * t, lift * math.sin(t * 2.2) / math.sin(math.pi / 2)
            slope = lift * 2.2 * math.cos(t * 2.2)
            n = (-slope * out[0], reach, -slope * out[1])
            n = (n[0], abs(n[1]) + 0.6, n[2])
            l = math.sqrt(sum(v * v for v in n))
            for e in (-1, 1):
                pos.append((d * out[0] + e * 0.22 * side[0], h, d * out[1] + e * 0.22 * side[1]))
                nor.append(tuple(v / l for v in n)); uv.append(((e + 1) / 2, 1 - t))
        for s in range(3):
            b = base + s * 2
            idx += [b, b + 2, b + 1, b + 1, b + 2, b + 3]
    parts = [b''.join(struct.pack('<3f', *p) for p in pos), b''.join(struct.pack('<3f', *n) for n in nor),
             b''.join(struct.pack('<2f', *t) for t in uv), b''.join(struct.pack('<H', i) for i in idx), buf.getvalue()]
    blob, views = b'', []
    for i, p in enumerate(parts):
        views.append({'buffer': 0, 'byteOffset': len(blob), 'byteLength': len(p)})
        if i < 3: views[-1]['target'] = 34962
        if i == 3: views[-1]['target'] = 34963
        blob += p + b'\0' * (-len(p) % 4)
    lo = [min(p[k] for p in pos) for k in range(3)]; hi = [max(p[k] for p in pos) for k in range(3)]
    g = {'asset': {'version': '2.0', 'generator': 'monolith tests/phone/gen/make_assets.py'}, 'scene': 0,
         'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0, 'name': 'fern'}],
         'meshes': [{'name': 'fern', 'primitives': [{'attributes': {'POSITION': 0, 'NORMAL': 1, 'TEXCOORD_0': 2},
                                                     'indices': 3, 'material': 0}]}],
         'materials': [{'name': 'fern', 'doubleSided': True, 'alphaMode': 'MASK', 'alphaCutoff': 0.5,
                        'pbrMetallicRoughness': {'baseColorTexture': {'index': 0}, 'metallicFactor': 0, 'roughnessFactor': 0.9}}],
         'textures': [{'source': 0, 'sampler': 0}], 'images': [{'bufferView': 4, 'mimeType': 'image/png'}],
         'samplers': [{'magFilter': 9728, 'minFilter': 9984, 'wrapS': 33071, 'wrapT': 33071}],
         'accessors': [{'bufferView': 0, 'componentType': 5126, 'count': len(pos), 'type': 'VEC3', 'min': lo, 'max': hi},
                       {'bufferView': 1, 'componentType': 5126, 'count': len(nor), 'type': 'VEC3'},
                       {'bufferView': 2, 'componentType': 5126, 'count': len(uv), 'type': 'VEC2'},
                       {'bufferView': 3, 'componentType': 5123, 'count': len(idx), 'type': 'SCALAR'}],
         'bufferViews': views, 'buffers': [{'byteLength': len(blob)}]}
    js = json.dumps(g, separators=(',', ':')).encode(); js += b' ' * (-len(js) % 4)
    with open(os.path.join(HERE, 'models', 'fern.glb'), 'wb') as f:
        f.write(struct.pack('<4sII', b'glTF', 2, 12 + 8 + len(js) + 8 + len(blob)))
        f.write(struct.pack('<II', len(js), 0x4E4F534A) + js + struct.pack('<II', len(blob), 0x004E4942) + blob)

for make in (grass, paving, plaster, wood, leaves, crate, sail, brick, sign, paint, fern):
    make()
