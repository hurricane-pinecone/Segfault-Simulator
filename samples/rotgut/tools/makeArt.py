#!/usr/bin/env python3
"""Makes Rotgut's art: its blocky models (with their animation clips), the gibs
a body comes apart into, and its sounds.

Everything is made here from nothing (no third-party assets), with only the
standard library. Models are glTF 2.0 with the buffer embedded; sounds are
16-bit mono .wav files.

Bodies are built in the engine's frame (metres, Z up, facing +X) and written
Y-up, as glTF wants; the engine turns them back on import. Each body part is
its own node with its own mesh, parented to its joint, so a part can be shot
off by destroying its node: the animator keeps playing what's left.
"""
import base64
import json
import math
import os
import random
import struct
import zlib

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))

# --- Maths -----------------------------------------------------------------


def quat_axis(axis, degrees):
    """A rotation of `degrees` about a unit axis, as (x, y, z, w)."""
    half = math.radians(degrees) / 2
    s = math.sin(half)
    return (axis[0] * s, axis[1] * s, axis[2] * s, math.cos(half))


def quat_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def euler(pitch=0.0, roll=0.0, yaw=0.0):
    """Degrees: pitch about Y (positive leans +X down / a hanging limb back),
    roll about X, yaw about Z; applied roll, then pitch, then yaw."""
    q = quat_axis((1, 0, 0), roll)
    q = quat_mul(quat_axis((0, 1, 0), pitch), q)
    return quat_mul(quat_axis((0, 0, 1), yaw), q)


def y_up(v):
    """A Z-up vector as glTF's Y-up one."""
    return (v[0], v[2], -v[1])


def y_up_quat(q):
    return (q[0], q[2], -q[1], q[3])


# --- Meshes ----------------------------------------------------------------

FACES = [  # normal, then the two axes across the face
    ((1, 0, 0), (0, 1, 0), (0, 0, 1)), ((-1, 0, 0), (0, 0, 1), (0, 1, 0)),
    ((0, 1, 0), (0, 0, 1), (1, 0, 0)), ((0, -1, 0), (1, 0, 0), (0, 0, 1)),
    ((0, 0, 1), (1, 0, 0), (0, 1, 0)), ((0, 0, -1), (0, 1, 0), (1, 0, 0)),
]


TEXTURE_TILE = 0.7  # metres a body texture spans before it repeats


def box(size, centre):
    """A box's positions, normals, UVs and indices (Z-up), each face its own
    four corners so the shading stays flat. The UVs lay a texture across each
    face at TEXTURE_TILE metres a repeat, shifted per box so neighbours don't
    match."""
    positions, normals, uvs, indices = [], [], [], []
    half = [s / 2 for s in size]
    shift = random.Random(hash((tuple(size), tuple(centre))) & 0xffff)
    off = (shift.random(), shift.random())
    for n, u, v in FACES:
        base = len(positions)
        for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            p = [centre[k] + half[k] * (n[k] + su * u[k] + sv * v[k]) for k in range(3)]
            positions.append(tuple(p))
            normals.append(n)
            uvs.append((sum(p[k] * u[k] for k in range(3)) / TEXTURE_TILE + off[0],
                        sum(p[k] * v[k] for k in range(3)) / TEXTURE_TILE + off[1]))
        indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    return positions, normals, uvs, indices


def rotate(q, v):
    """`v` turned by the quaternion `q` (x, y, z, w)."""
    x, y, z, w = q
    tx, ty, tz = 2 * (y * v[2] - z * v[1]), 2 * (z * v[0] - x * v[2]), 2 * (x * v[1] - y * v[0])
    return (v[0] + w * tx + y * tz - z * ty,
            v[1] + w * ty + z * tx - x * tz,
            v[2] + w * tz + x * ty - y * tx)


def _sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _unit(v):
    length = math.sqrt(_dot(v, v)) or 1.0
    return (v[0] / length, v[1] / length, v[2] / length)


def solid(size, centre, opts):
    """A shaped part's positions, normals, UVs and indices (Z-up), `size` its
    bottom's width and depth and its height (a cylinder's: its bounds).
    opts: 'top' (x, y), the top face's size as a share of the bottom's (a
    cylinder's: of its radius at its +axis end); 'shift' (x, y), how far the
    top sits from the bottom (a slanted pillar); 'cyl', a cylinder along 'x',
    'y' or 'z', with 'sides' faces round, smooth-shaded; 'rot', (pitch, roll,
    yaw) degrees about its centre. Faces are mapped flat on the two world axes
    across them, TEXTURE_TILE metres a repeat."""
    positions, normals, uvs, indices = [], [], [], []
    top = opts.get('top', (1.0, 1.0))
    turn = euler(*opts['rot']) if 'rot' in opts else None
    shift = random.Random(hash((tuple(size), tuple(centre))) & 0xffff)
    off = (shift.random(), shift.random())

    def turned(v):
        return rotate(turn, v) if turn else v

    def face(points, point_normals=None, uv=None):
        """A flat or smooth polygon, wound to face out (away from the part's
        centre, or along its normals)."""
        local = [turned(p) for p in points]
        world = [tuple(centre[k] + p[k] for k in range(3)) for p in local]
        if point_normals is None:
            n = _unit(_cross(_sub(local[1], local[0]), _sub(local[2], local[0])))
            mid = tuple(sum(p[k] for p in local) / len(local) for k in range(3))
            if _dot(mid, n) < 0:
                n = (-n[0], -n[1], -n[2])
            point_normals = [n] * len(points)
        else:
            point_normals = [_unit(turned(n)) for n in point_normals]
        n = tuple(sum(v[k] for v in point_normals) for k in range(3))
        axis = max(range(3), key=lambda k: abs(n[k]))
        a, b = [k for k in range(3) if k != axis]
        base = len(positions)
        for i, p in enumerate(world):
            positions.append(p)
            normals.append(point_normals[i])
            if uv:
                uvs.append((uv[i][0] / TEXTURE_TILE + off[0], uv[i][1] / TEXTURE_TILE + off[1]))
            else:
                uvs.append((p[a] / TEXTURE_TILE + off[0], p[b] / TEXTURE_TILE + off[1]))
        for i in range(1, len(world) - 1):
            facing = _cross(_sub(world[i], world[0]), _sub(world[i + 1], world[0]))
            if _dot(facing, n) >= 0:
                indices.extend([base, base + i, base + i + 1])
            else:
                indices.extend([base, base + i + 1, base + i])

    if 'cyl' in opts:
        axis = 'xyz'.index(opts['cyl'])
        across = [k for k in range(3) if k != axis]
        radius = (size[across[0]] / 2, size[across[1]] / 2)
        half = size[axis] / 2
        sides = opts.get('sides', 12)
        slope = radius[0] * (1.0 - top[0]) / (2 * half) if half else 0.0

        def point(i, end):
            angle = 2 * math.pi * i / sides
            scale = top[0] if end > 0 else 1.0
            p = [0.0, 0.0, 0.0]
            p[across[0]] = math.cos(angle) * radius[0] * scale
            p[across[1]] = math.sin(angle) * radius[1] * scale
            p[axis] = end * half
            return tuple(p)

        def side_normal(i):
            angle = 2 * math.pi * i / sides
            n = [0.0, 0.0, 0.0]
            n[across[0]] = math.cos(angle) / max(radius[0], 1e-6)
            n[across[1]] = math.sin(angle) / max(radius[1], 1e-6)
            length = math.hypot(n[across[0]], n[across[1]])
            n[across[0]] /= length
            n[across[1]] /= length
            n[axis] = slope
            return _unit(n)

        round_by = math.pi * (radius[0] + radius[1]) / sides
        for i in range(sides):
            j = (i + 1) % sides
            face([point(i, -1), point(j, -1), point(j, 1), point(i, 1)],
                 [side_normal(i), side_normal(j), side_normal(j), side_normal(i)],
                 [(i * round_by, -half), ((i + 1) * round_by, -half),
                  ((i + 1) * round_by, half), (i * round_by, half)])
        face([point(i, 1) for i in range(sides)])
        face([point(i, -1) for i in range(sides)])
    else:
        sx, sy, sz = size
        dx, dy = opts.get('shift', (0.0, 0.0))
        corners = ((-1, -1), (1, -1), (1, 1), (-1, 1))
        bottom = [(-dx / 2 + a * sx / 2, -dy / 2 + b * sy / 2, -sz / 2) for a, b in corners]
        upper = [(dx / 2 + a * sx * top[0] / 2, dy / 2 + b * sy * top[1] / 2, sz / 2)
                 for a, b in corners]
        face(bottom)
        face(upper)
        for i in range(4):
            j = (i + 1) % 4
            face([bottom[i], bottom[j], upper[j], upper[i]])
    return positions, normals, uvs, indices


class Model:
    """A glTF file being built: nodes with meshes, materials and clips."""

    def __init__(self, name):
        self.name = name
        self.nodes, self.meshes, self.materials = [], [], []
        self.material_index = {}
        self.blob = bytearray()
        self.views, self.accessors = [], []
        self.animations = []
        self.images = []

    def material(self, name, colour, rough=0.9, metal=0.0, glow=None, texture=None):
        """A material by name (made once): `texture`, a picture's path under
        the project, multiplies its colour."""
        if name not in self.material_index:
            m = {'name': name, 'pbrMetallicRoughness': {
                'baseColorFactor': list(colour) + [1.0], 'metallicFactor': metal,
                'roughnessFactor': rough}}
            if glow:
                m['emissiveFactor'] = list(glow)
            if texture:
                if texture not in self.images:
                    self.images.append(texture)
                m['pbrMetallicRoughness']['baseColorTexture'] = {
                    'index': self.images.index(texture)}
            self.material_index[name] = len(self.materials)
            self.materials.append(m)
        return self.material_index[name]

    def _data(self, data, target=None):
        while len(self.blob) % 4:
            self.blob.append(0)
        view = {'buffer': 0, 'byteOffset': len(self.blob), 'byteLength': len(data)}
        if target:
            view['target'] = target
        self.blob += data
        self.views.append(view)
        return len(self.views) - 1

    def _accessor(self, view, kind, count, component=5126, lo=None, hi=None):
        a = {'bufferView': view, 'componentType': component, 'count': count, 'type': kind}
        if lo is not None:
            a['min'], a['max'] = lo, hi
        self.accessors.append(a)
        return len(self.accessors) - 1

    def mesh(self, name, parts):
        """parts: (size, centre, material) boxes, or (size, centre, material,
        opts) shaped parts (solid()), in the node's frame. Each material's
        parts are one primitive, drawn at once."""
        by_material = {}
        for part in parts:
            size, centre, material = part[:3]
            made = box(size, centre) if len(part) == 3 else solid(size, centre, part[3])
            into = by_material.setdefault(material, ([], [], [], []))
            base = len(into[0])
            for k in range(3):
                into[k].extend(made[k])
            into[3].extend(base + i for i in made[3])
        primitives = []
        for material, (positions, normals, uvs, indices) in by_material.items():
            assert len(positions) < 65536, name
            up = [y_up(p) for p in positions]
            lo = [min(p[k] for p in up) for k in range(3)]
            hi = [max(p[k] for p in up) for k in range(3)]
            pv = self._data(b''.join(struct.pack('<3f', *p) for p in up), 34962)
            nv = self._data(b''.join(struct.pack('<3f', *y_up(n)) for n in normals), 34962)
            iv = self._data(b''.join(struct.pack('<H', i) for i in indices), 34963)
            tv = self._data(b''.join(struct.pack('<2f', *uv) for uv in uvs), 34962)
            primitives.append({
                'attributes': {'POSITION': self._accessor(pv, 'VEC3', len(up), lo=lo, hi=hi),
                               'NORMAL': self._accessor(nv, 'VEC3', len(normals)),
                               'TEXCOORD_0': self._accessor(tv, 'VEC2', len(uvs))},
                'indices': self._accessor(iv, 'SCALAR', len(indices), 5123),
                'material': material})
        self.meshes.append({'name': name, 'primitives': primitives})
        return len(self.meshes) - 1

    def node(self, name, at=(0, 0, 0), parts=None, parent=None, rotation=None):
        node = {'name': name, 'translation': list(y_up(at))}
        if rotation:
            node['rotation'] = list(y_up_quat(rotation))
        if parts:
            node['mesh'] = self.mesh(name, parts)
        self.nodes.append(node)
        index = len(self.nodes) - 1
        if parent is not None:
            self.nodes[parent].setdefault('children', []).append(index)
        return index

    def find(self, name):
        return next(i for i, n in enumerate(self.nodes) if n['name'] == name)

    def clip(self, name, length, tracks):
        """tracks: {(node name, 'rotation'|'translation'): [(time, value), ...]},
        rotations as (pitch, roll, yaw) degrees, translations Z-up. A track's
        keys are spread evenly over the clip when given as bare values."""
        samplers, channels = [], []
        for (node, path), keys in tracks.items():
            if not isinstance(keys[0], tuple) or len(keys[0]) != 2 or \
                    not isinstance(keys[0][1], tuple):
                keys = [(length * i / (len(keys) - 1), k) for i, k in enumerate(keys)]
            times = [t for t, _ in keys]
            tv = self._data(b''.join(struct.pack('<f', t) for t in times))
            ti = self._accessor(tv, 'SCALAR', len(times), lo=[min(times)], hi=[max(times)])
            if path == 'rotation':
                values = b''.join(struct.pack('<4f', *y_up_quat(euler(*v))) for _, v in keys)
                kind = 'VEC4'
            else:
                values = b''.join(struct.pack('<3f', *y_up(v)) for _, v in keys)
                kind = 'VEC3'
            vi = self._accessor(self._data(values), kind, len(keys))
            samplers.append({'input': ti, 'output': vi, 'interpolation': 'LINEAR'})
            channels.append({'sampler': len(samplers) - 1,
                             'target': {'node': self.find(node), 'path': path}})
        self.animations.append({'name': name, 'samplers': samplers, 'channels': channels})

    def save(self, relative):
        roots = [i for i in range(len(self.nodes))
                 if not any(i in n.get('children', []) for n in self.nodes)]
        gltf = {
            'asset': {'version': '2.0', 'generator': 'Rotgut makeArt.py'},
            'scene': 0, 'scenes': [{'nodes': roots}],
            'nodes': self.nodes, 'meshes': self.meshes, 'materials': self.materials,
            'buffers': [{'byteLength': len(self.blob),
                         'uri': 'data:application/octet-stream;base64,' +
                                base64.b64encode(bytes(self.blob)).decode()}],
            'bufferViews': self.views, 'accessors': self.accessors,
        }
        if self.animations:
            gltf['animations'] = self.animations
        if self.images:
            folder = os.path.dirname(relative)
            gltf['images'] = [{'uri': os.path.relpath(image, folder)} for image in self.images]
            gltf['samplers'] = [{'magFilter': 9729, 'minFilter': 9987,
                                 'wrapS': 10497, 'wrapT': 10497}]
            gltf['textures'] = [{'source': i, 'sampler': 0} for i in range(len(self.images))]
        path = os.path.join(ROOT, relative)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as out:
            json.dump(gltf, out, indent=1)
            out.write('\n')


# --- Bodies ----------------------------------------------------------------

STREET_LIGHT_HEIGHT = 6.0  # the pole, metres
STREET_LIGHT_REACH = 1.6   # the arm, from the pole to the lamp's middle

# Joints, Z-up, from their parent: the same for every body, so one set of
# clips fits all and the game knows where each part meets the body.
HIPS_HEIGHT = 0.92
SHOULDER = (0.0, 0.29, 0.5)   # from the torso (y: left)
HIP = (0.0, 0.11, -0.05)      # from the hips
NECK = (0.0, 0.0, 0.6)        # from the torso


def shade(colour, k):
    """A colour made lighter (k > 1) or darker (k < 1)."""
    return tuple(min(1.0, c * k) for c in colour)


# Textures bodies are painted with (body_textures() draws them).
CLOTH_GRIME = 'assets/textures/body/clothGrime.png'
CLOTH_WORN = 'assets/textures/body/clothWorn.png'
SKIN_ROT = 'assets/textures/body/skinRot.png'

# How each body looks. Zombies come in kinds, each in a few looks; a look's
# `scale` makes it taller or broader, its `walk` how it moves.
ZOMBIE_KINDS = ('civilian', 'office', 'worker', 'runner', 'bloater', 'brute')
ZOMBIE_LOOKS = {
    'civilian': [
        dict(skin=(0.42, 0.52, 0.34), shirt=(0.42, 0.14, 0.12), pants=(0.16, 0.2, 0.3),
             hair='patchy', hair_colour=(0.16, 0.12, 0.08), extras={'jaw', 'gut', 'torn_knee'},
             scale=(1.0, 1.0, 1.0), walk='walk'),
        dict(skin=(0.5, 0.52, 0.5), shirt=(0.36, 0.37, 0.38), pants=(0.4, 0.36, 0.26),
             hair='full', hair_colour=(0.08, 0.07, 0.06), extras={'hoodie', 'ribs', 'bare_foot'},
             scale=(0.96, 0.96, 1.05), walk='limp'),
        dict(skin=(0.52, 0.44, 0.5), shirt=(0.62, 0.6, 0.52), pants=(0.12, 0.13, 0.18),
             hair='skull', hair_colour=(0.3, 0.22, 0.12), extras={'sleeveless', 'jaw', 'gut'},
             scale=(1.08, 1.08, 0.97), walk='lurch'),
        dict(skin=(0.6, 0.58, 0.42), shirt=(0.16, 0.3, 0.2), pants=(0.22, 0.2, 0.18),
             hair='full', hair_colour=(0.42, 0.3, 0.16), extras={'plaid', 'torn_sleeve', 'ribs'},
             scale=(0.94, 0.94, 0.94), walk='walk'),
    ],
    'office': [
        dict(skin=(0.5, 0.55, 0.45), shirt=(0.74, 0.72, 0.66), pants=(0.14, 0.14, 0.16),
             hair='full', hair_colour=(0.1, 0.08, 0.07), extras={'collar', 'tie', 'jaw'},
             tie=(0.5, 0.06, 0.06), scale=(1.06, 1.06, 1.04), walk='lurch'),
        dict(skin=(0.46, 0.5, 0.46), shirt=(0.6, 0.66, 0.76), pants=(0.2, 0.2, 0.22),
             hair='patchy', hair_colour=(0.5, 0.48, 0.44),
             extras={'collar', 'tie', 'jacket', 'long_sleeves', 'gut'},
             tie=(0.1, 0.14, 0.36), jacket=(0.12, 0.14, 0.2), scale=(1.1, 1.1, 1.0), walk='walk'),
        dict(skin=(0.56, 0.5, 0.52), shirt=(0.74, 0.72, 0.66), pants=(0.1, 0.1, 0.12),
             hair='skull', hair_colour=(0.12, 0.1, 0.08),
             extras={'collar', 'tie', 'long_sleeves', 'ribs', 'torn_knee'},
             tie=(0.3, 0.05, 0.2), scale=(1.0, 1.0, 1.07), walk='limp'),
    ],
    'worker': [
        dict(skin=(0.38, 0.46, 0.36), shirt=(0.3, 0.34, 0.4), pants=(0.22, 0.26, 0.36),
             hair='hardhat', hair_colour=(0.9, 0.72, 0.1), extras={'vest', 'boots', 'jaw'},
             scale=(1.0, 1.0, 1.0), walk='walk'),
        dict(skin=(0.46, 0.48, 0.4), shirt=(0.62, 0.58, 0.5), pants=(0.2, 0.3, 0.45),
             hair='patchy', hair_colour=(0.2, 0.14, 0.08), extras={'vest', 'boots', 'gut'},
             scale=(1.06, 1.06, 0.98), walk='lurch'),
        dict(skin=(0.44, 0.42, 0.46), shirt=(0.75, 0.4, 0.1), pants=(0.24, 0.22, 0.2),
             hair='hardhat', hair_colour=(0.92, 0.92, 0.88),
             extras={'boots', 'sleeveless', 'ribs', 'torn_knee'}, scale=(0.95, 0.95, 1.02),
             walk='limp'),
    ],
    # Fresh, gaunt and fast: they sprint.
    'runner': [
        dict(skin=(0.6, 0.55, 0.5), shirt=(0.2, 0.36, 0.55), pants=(0.15, 0.15, 0.17),
             hair='full', hair_colour=(0.12, 0.09, 0.07), extras={'sleeveless', 'ribs', 'jaw'},
             scale=(0.88, 0.88, 1.04), walk='sprint'),
        dict(skin=(0.56, 0.5, 0.48), shirt=(0.55, 0.12, 0.3), pants=(0.3, 0.3, 0.32),
             hair='patchy', hair_colour=(0.35, 0.2, 0.1), extras={'torn_knee', 'bare_foot'},
             scale=(0.9, 0.9, 1.0), walk='sprint'),
    ],
    # Swollen with rot: slow, and they burst.
    'bloater': [
        dict(skin=(0.46, 0.56, 0.28), shirt=(0.5, 0.48, 0.36), pants=(0.25, 0.22, 0.16),
             hair='skull', hair_colour=(0.2, 0.18, 0.1), extras={'sleeveless', 'gut', 'ribs'},
             scale=(1.5, 1.45, 0.98), walk='lurch'),
        dict(skin=(0.5, 0.58, 0.3), shirt=(0.32, 0.34, 0.24), pants=(0.18, 0.18, 0.2),
             hair='patchy', hair_colour=(0.1, 0.1, 0.06), extras={'gut', 'torn_sleeve'},
             scale=(1.45, 1.5, 0.96), walk='limp'),
    ],
    # Huge and slow, they take a magazine and throw the living about.
    'brute': [
        dict(skin=(0.4, 0.42, 0.38), shirt=(0.2, 0.2, 0.22), pants=(0.2, 0.24, 0.32),
             hair='skull', hair_colour=(0.1, 0.1, 0.1), extras={'sleeveless', 'boots', 'jaw'},
             scale=(1.4, 1.45, 1.3), walk='lurch'),
    ],
}
ZOMBIE_EYES = {'civilian': ((0.9, 0.85, 0.3), (2.0, 1.6, 0.2)),
               'office': ((0.9, 0.2, 0.1), (2.2, 0.3, 0.1)),
               'worker': ((0.9, 0.85, 0.3), (2.0, 1.6, 0.2)),
               'runner': ((0.95, 0.95, 0.9), (2.6, 2.6, 2.4)),
               'bloater': ((0.7, 0.9, 0.2), (1.6, 2.4, 0.2)),
               'brute': ((0.9, 0.15, 0.05), (3.0, 0.3, 0.05))}

# Survivors who can join the party: name -> look.
RECRUIT_LOOKS = {
    'marcy': dict(skin=(0.78, 0.58, 0.46), shirt=(0.62, 0.6, 0.55), pants=(0.16, 0.2, 0.3),
                  jacket=(0.36, 0.1, 0.1), hair='long', hair_colour=(0.42, 0.16, 0.08),
                  extras={'jacket', 'long_sleeves', 'boots', 'human'}),
    'dale': dict(skin=(0.82, 0.62, 0.5), shirt=(0.2, 0.32, 0.18), pants=(0.3, 0.26, 0.18),
                 jacket=(0.5, 0.32, 0.12), hair='cap', hair_colour=(0.45, 0.42, 0.38),
                 cap=(0.9, 0.42, 0.08), extras={'jacket', 'plaid', 'boots', 'gloves', 'human'}),
    'rosa': dict(skin=(0.6, 0.42, 0.3), shirt=(0.15, 0.15, 0.17), pants=(0.12, 0.12, 0.14),
                 hair='full', hair_colour=(0.05, 0.04, 0.04),
                 extras={'hoodie', 'long_sleeves', 'gloves', 'human'}),
    'tom': dict(skin=(0.4, 0.27, 0.18), shirt=(0.7, 0.72, 0.75), pants=(0.1, 0.11, 0.16),
                jacket=(0.1, 0.12, 0.2), hair='patchy', hair_colour=(0.06, 0.05, 0.04),
                extras={'jacket', 'long_sleeves', 'boots', 'human'}),
}

PLAYER_LOOK = dict(
    skin=(0.85, 0.66, 0.52), shirt=(0.55, 0.52, 0.46), pants=(0.18, 0.22, 0.32),
    jacket=(0.22, 0.27, 0.19), hair='full', hair_colour=(0.2, 0.13, 0.08),
    extras={'jacket', 'long_sleeves', 'gloves', 'boots', 'backpack', 'human'})


def zombie_look(kind, index):
    """A zombie look with its kind's eyes."""
    look = dict(ZOMBIE_LOOKS[kind][index])
    look['eye'], look['glow'] = ZOMBIE_EYES[kind]
    return look


def body_parts(m, look):
    """The parts of a body: {part: (size, centre, material) boxes}, each in its
    joint's frame (x forward, y left, z up). The node each part hangs from is
    what the game shoots apart, so extras stay on their part."""
    extras = look.get('extras', set())
    human = 'human' in extras
    skin_texture = None if human else SKIN_ROT
    cloth_texture = CLOTH_WORN if human else CLOTH_GRIME
    skin = m.material('Skin', look['skin'], 0.85, texture=skin_texture)
    shirt = m.material('Shirt', look['shirt'], 0.95, texture=cloth_texture)
    pants = m.material('Pants', look['pants'], 0.95, texture=cloth_texture)
    shoe = m.material('Shoe', (0.08, 0.07, 0.06), 0.8)
    flesh = m.material('Flesh', (0.42, 0.02, 0.02), 0.35)
    gore = m.material('Gore', (0.22, 0.01, 0.01), 0.3)
    bone = m.material('Bone', (0.72, 0.68, 0.56), 0.6)
    dark = m.material('Mouth', (0.05, 0.01, 0.01), 0.9)
    hair = m.material('Hair', look.get('hair_colour', (0.1, 0.08, 0.06)), 0.95)
    leather = m.material('Leather', (0.22, 0.14, 0.08), 0.7)
    torso_cloth = shirt
    if 'jacket' in extras:
        torso_cloth = m.material('Jacket', look['jacket'], 0.9, texture=cloth_texture)
    if 'plaid' in extras:
        shirt_dark = m.material('Plaid', shade(look['shirt'], 0.55), 0.95, texture=cloth_texture)

    head = [((0.28, 0.26, 0.3), (0.02, 0, 0.15), skin),
            ((0.04, 0.05, 0.07), (0.175, 0, 0.14), skin),                 # nose
            ((0.03, 0.24, 0.035), (0.165, 0, 0.225), skin),               # brow
            ((0.06, 0.035, 0.08), (0.0, 0.14, 0.16), skin),               # ears
            ((0.06, 0.035, 0.08), (0.0, -0.14, 0.16), skin),
            ((0.08, 0.08, 0.03), (0, 0, 0.0), flesh)]                     # stump
    if human:
        white = m.material('EyeWhite', (0.9, 0.88, 0.84), 0.4)
        pupil = m.material('Pupil', (0.12, 0.08, 0.05), 0.3)
        lip = m.material('Lip', shade(look['skin'], 0.6), 0.8)
        head += [((0.02, 0.06, 0.035), (0.162, 0.065, 0.19), white),
                 ((0.02, 0.06, 0.035), (0.162, -0.065, 0.19), white),
                 ((0.02, 0.025, 0.03), (0.168, 0.06, 0.19), pupil),
                 ((0.02, 0.025, 0.03), (0.168, -0.06, 0.19), pupil),
                 ((0.02, 0.09, 0.014), (0.162, 0, 0.08), lip),
                 ((0.03, 0.2, 0.05), (0.15, 0, 0.03), m.material(
                     'Stubble', shade(look['hair_colour'], 1.3), 0.95))]
    else:
        eye = m.material('Eye', look['eye'], 0.4, glow=look['glow'])
        head += [((0.03, 0.06, 0.04), (0.165, 0.065, 0.19), eye),
                 ((0.03, 0.06, 0.04), (0.165, -0.065, 0.19), eye)]
        if 'jaw' in extras:
            # Hanging open: teeth above, a dark gap, the jaw dropped below.
            head += [((0.02, 0.15, 0.07), (0.163, 0, 0.07), dark),
                     ((0.025, 0.13, 0.02), (0.168, 0, 0.098), bone),
                     ((0.15, 0.2, 0.05), (0.1, 0, 0.01), skin),
                     ((0.02, 0.12, 0.015), (0.172, 0, 0.042), bone)]
        else:
            head += [((0.04, 0.16, 0.05), (0.16, 0, 0.06), flesh)]
    style = look.get('hair')
    if style == 'full':
        head += [((0.27, 0.27, 0.05), (0.01, 0, 0.315), hair),
                 ((0.05, 0.27, 0.2), (-0.125, 0, 0.2), hair),
                 ((0.12, 0.02, 0.1), (-0.04, 0.135, 0.24), hair),
                 ((0.12, 0.02, 0.1), (-0.04, -0.135, 0.24), hair)]
    elif style == 'patchy':
        head += [((0.09, 0.08, 0.03), (-0.04, 0.06, 0.31), hair),
                 ((0.08, 0.07, 0.03), (0.05, -0.05, 0.31), hair),
                 ((0.06, 0.1, 0.08), (-0.125, -0.06, 0.22), hair)]
    elif style == 'skull':
        # The scalp torn back off the skull.
        head += [((0.13, 0.12, 0.012), (0.03, 0.04, 0.302), flesh),
                 ((0.1, 0.09, 0.02), (0.03, 0.04, 0.305), bone),
                 ((0.08, 0.1, 0.03), (-0.08, -0.07, 0.31), hair)]
    elif style == 'cap':
        # Hair under a cap, its peak forward.
        cap = m.material('Cap', look['cap'], 0.85)
        head += [((0.05, 0.27, 0.16), (-0.125, 0, 0.18), hair),
                 ((0.29, 0.28, 0.07), (0.01, 0, 0.325), cap),
                 ((0.14, 0.24, 0.015), (0.19, 0, 0.3), cap)]
    elif style == 'long':
        # Hair down past the neck at the back and sides.
        head += [((0.27, 0.27, 0.05), (0.01, 0, 0.315), hair),
                 ((0.06, 0.28, 0.36), (-0.13, 0, 0.12), hair),
                 ((0.16, 0.025, 0.24), (-0.05, 0.14, 0.16), hair),
                 ((0.16, 0.025, 0.24), (-0.05, -0.14, 0.16), hair)]
    elif style == 'hardhat':
        hat = m.material('Hat', look['hair_colour'], 0.5)
        head += [((0.3, 0.29, 0.08), (0.02, 0, 0.335), hat),
                 ((0.38, 0.33, 0.015), (0.05, 0, 0.3), hat)]

    torso = [((0.24, 0.44, 0.56), (0, 0, 0.3), torso_cloth),
             ((0.1, 0.1, 0.06), (0, 0, 0.58), flesh),          # neck
             ((0.1, 0.06, 0.1), (0, 0.22, 0.5), flesh),        # shoulders
             ((0.1, 0.06, 0.1), (0, -0.22, 0.5), flesh)]
    if 'jacket' in extras:
        # Open down the front over the shirt.
        torso += [((0.01, 0.16, 0.54), (0.123, 0, 0.3), shirt)]
    if 'plaid' in extras:
        for z in (0.12, 0.28, 0.44):
            torso.append(((0.246, 0.446, 0.04), (0, 0, z), shirt_dark))
        for y in (-0.14, 0.0, 0.14):
            torso.append(((0.246, 0.03, 0.56), (0, y, 0.3), shirt_dark))
    if 'collar' in extras:
        collar = m.material('Collar', shade(look['shirt'], 1.15), 0.9, texture=cloth_texture)
        torso.append(((0.07, 0.22, 0.05), (0.09, 0, 0.565), collar))
    if 'tie' in extras:
        tie = m.material('Tie', look['tie'], 0.6)
        torso += [((0.015, 0.07, 0.32), (0.127, 0, 0.36), tie),
                  ((0.03, 0.08, 0.05), (0.127, 0, 0.53), tie)]
    if 'hoodie' in extras:
        torso += [((0.09, 0.34, 0.1), (-0.12, 0, 0.56), shirt),
                  ((0.01, 0.24, 0.1), (0.123, 0, 0.16),
                   m.material('Pocket', shade(look['shirt'], 0.75), 0.95, texture=cloth_texture))]
    if 'vest' in extras:
        vest = m.material('Vest', (0.95, 0.5, 0.06), 0.8, texture=cloth_texture)
        band = m.material('Band', (0.85, 0.85, 0.7), 0.4, glow=(0.25, 0.25, 0.2))
        torso += [((0.26, 0.46, 0.42), (0, 0, 0.33), vest),
                  ((0.27, 0.47, 0.035), (0, 0, 0.24), band),
                  ((0.27, 0.47, 0.035), (0, 0, 0.42), band)]
    if 'gut' in extras:
        # Torn open at the belly, guts spilling.
        torso += [((0.02, 0.17, 0.14), (0.122, 0.07, 0.17), flesh),
                  ((0.06, 0.07, 0.05), (0.15, 0.09, 0.13), gore),
                  ((0.05, 0.06, 0.07), (0.145, 0.04, 0.08), flesh)]
    if 'ribs' in extras:
        torso += [((0.01, 0.15, 0.17), (0.121, -0.09, 0.37), dark)]
        for z in (0.32, 0.37, 0.42):
            torso.append(((0.02, 0.16, 0.022), (0.127, -0.09, z), bone))
    if 'backpack' in extras:
        pack = m.material('Pack', (0.3, 0.25, 0.17), 0.9, texture=cloth_texture)
        strap = m.material('Strap', (0.1, 0.09, 0.08), 0.8)
        torso += [((0.13, 0.32, 0.34), (-0.19, 0, 0.33), pack),
                  ((0.14, 0.33, 0.08), (-0.19, 0, 0.47), strap),
                  ((0.02, 0.045, 0.52), (0.126, 0.12, 0.32), strap),
                  ((0.02, 0.045, 0.52), (0.126, -0.12, 0.32), strap)]
    if not human:
        # Torn through at the back.
        torso.append(((0.01, 0.14, 0.12), (-0.121, 0.08, 0.3), skin))

    belt_metal = m.material('Buckle', (0.6, 0.58, 0.5), 0.3, 0.8)
    hips = [((0.24, 0.36, 0.18), (0, 0, 0), pants),
            ((0.25, 0.37, 0.04), (0, 0, 0.07), leather),
            ((0.01, 0.05, 0.035), (0.126, 0, 0.07), belt_metal),
            # Raw sockets, hidden inside the legs until one comes off.
            ((0.12, 0.12, 0.04), (0, 0.11, -0.09), flesh),
            ((0.12, 0.12, 0.04), (0, -0.11, -0.09), flesh)]

    # Arms hang from the shoulder down -z; the hand reaches to about -0.78.
    sleeve = torso_cloth if 'jacket' in extras else shirt
    if 'sleeveless' in extras:
        arm = [((0.12, 0.12, 0.26), (0, 0, -0.12), skin)]
    elif 'long_sleeves' in extras:
        arm = [((0.13, 0.13, 0.5), (0, 0, -0.24), sleeve),
               ((0.135, 0.135, 0.04), (0, 0, -0.48), sleeve)]
    else:
        arm = [((0.13, 0.13, 0.26), (0, 0, -0.12), sleeve)]
    arm += [((0.12, 0.12, 0.38), (0, 0, -0.43), skin),
            ((0.08, 0.08, 0.03), (0, 0, 0.0), flesh)]
    if 'torn_sleeve' in extras:
        arm.append(((0.135, 0.135, 0.04), (0, 0, -0.27), shade_material(m, 'Rag', look['shirt'])))
    if 'gloves' in extras:
        glove = m.material('Glove', (0.1, 0.09, 0.08), 0.8)
        arm += [((0.11, 0.1, 0.12), (0.01, 0, -0.67), glove),
                ((0.06, 0.09, 0.06), (0.05, 0, -0.75), glove)]
    else:
        arm += [((0.11, 0.09, 0.12), (0.01, 0, -0.67), skin),
                ((0.05, 0.08, 0.08), (0.045, 0, -0.76), skin)]
    if not human:
        arm.append(((0.02, 0.06, 0.08), (0.061, 0, -0.4), flesh))

    leg = [((0.16, 0.16, 0.85), (0, 0, -0.42), pants),
           ((0.1, 0.1, 0.03), (0, 0, 0.0), flesh)]
    if 'boots' in extras:
        leg += [((0.27, 0.18, 0.1), (0.05, 0, -0.83), leather),
                ((0.175, 0.175, 0.12), (0, 0, -0.74), leather)]
    else:
        leg.append(((0.26, 0.17, 0.08), (0.05, 0, -0.84), shoe))
    if not human:
        leg.append(((0.165, 0.165, 0.03), (0, 0, -0.68), shade_material(m, 'Cuff', look['pants'])))
    if 'torn_knee' in extras:
        leg += [((0.01, 0.1, 0.11), (0.081, 0, -0.45), skin),
                ((0.012, 0.05, 0.05), (0.083, 0.01, -0.46), flesh)]
    bare = list(leg)
    if 'bare_foot' in extras:
        bare = [b for b in leg if b[2] != shoe] + [((0.24, 0.14, 0.07), (0.05, 0, -0.845), skin)]

    return {'Hips': hips, 'Torso': torso, 'Head': head, 'ArmL': arm, 'ArmR': arm,
            'Leg': leg, 'LegBare': bare}


def shade_material(m, name, colour):
    """A ragged, darker take on a cloth colour."""
    return m.material(name, shade(colour, 0.6), 0.95, texture=CLOTH_GRIME)


def build_body(name, look, hand=False):
    """A whole body: Rig > Hips > (Torso > (Head, ArmL, ArmR), LegL, LegR),
    and a Hand at the end of the right arm to hold a gun if `hand`."""
    m = Model(name)
    parts = body_parts(m, look)
    rig = m.node('Rig')
    hips = m.node('Hips', (0, 0, HIPS_HEIGHT), parts['Hips'], rig)
    torso = m.node('Torso', (0, 0, 0.09), parts['Torso'], hips)
    m.node('Head', NECK, parts['Head'], torso)
    m.node('ArmL', SHOULDER, parts['ArmL'], torso)
    arm_r = m.node('ArmR', (SHOULDER[0], -SHOULDER[1], SHOULDER[2]), parts['ArmR'], torso)
    if hand:
        # A gun's +X (its barrel) along the arm, its +Z away from the palm:
        # forward and up as the arm aims.
        m.node('Hand', (0, 0, -0.58), None, arm_r, rotation=euler(90))
    m.node('LegL', HIP, parts['Leg'], hips)
    m.node('LegR', (HIP[0], -HIP[1], HIP[2]), parts['LegBare'], hips)
    return m


def tile_noise(size, cells, seed):
    """Smooth value noise in 0..1 that tiles: `cells` lumps across."""
    rng = random.Random(seed)
    lattice = [[rng.random() for _ in range(cells)] for _ in range(cells)]
    out = []
    for y in range(size):
        fy = y * cells / size
        y0 = int(fy)
        ty = fy - y0
        ty = ty * ty * (3 - 2 * ty)
        row_a, row_b = lattice[y0 % cells], lattice[(y0 + 1) % cells]
        row = []
        for x in range(size):
            fx = x * cells / size
            x0 = int(fx)
            tx = fx - x0
            tx = tx * tx * (3 - 2 * tx)
            a = row_a[x0 % cells] + (row_a[(x0 + 1) % cells] - row_a[x0 % cells]) * tx
            b = row_b[x0 % cells] + (row_b[(x0 + 1) % cells] - row_b[x0 % cells]) * tx
            row.append(a + (b - a) * ty)
        out.append(row)
    return out


def fbm(size, cells, seed, octaves=3):
    """Layered tiling noise, 0..1."""
    total = [[0.0] * size for _ in range(size)]
    weight, amount = 0.0, 1.0
    for o in range(octaves):
        layer = tile_noise(size, cells * 2 ** o, seed + o * 101)
        for y in range(size):
            for x in range(size):
                total[y][x] += layer[y][x] * amount
        weight += amount
        amount *= 0.5
    return [[v / weight for v in row] for row in total]


def mix(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


def smooth(edge0, edge1, v):
    t = min(1.0, max(0.0, (v - edge0) / (edge1 - edge0)))
    return t * t * (3 - 2 * t)


def body_textures(size=128):
    """The pictures bodies are painted with, multiplied over each material's
    colour: grimy blood-soaked cloth, merely worn cloth, and rotting skin."""
    grain = fbm(size, 16, 5, 2)
    dirt = fbm(size, 3, 11)
    blood = fbm(size, 4, 23)
    rot = fbm(size, 3, 37)
    bruise = fbm(size, 4, 41)
    veins = fbm(size, 5, 53, 2)

    def cloth(bloody):
        rows = []
        for y in range(size):
            row = bytearray()
            for x in range(size):
                weave = 0.96 + 0.04 * ((x + y) % 2)
                c = (0.82 + 0.18 * grain[y][x]) * weave
                colour = (c, c, c)
                colour = mix(colour, (0.55, 0.47, 0.38), smooth(0.55, 0.72, dirt[y][x]) * 0.8)
                if bloody:
                    colour = mix(colour, (0.5, 0.08, 0.06), smooth(0.6, 0.7, blood[y][x]))
                    colour = mix(colour, (0.28, 0.04, 0.03), smooth(0.7, 0.78, blood[y][x]))
                row += bytes(int(255 * min(1.0, v)) for v in colour) + b'\xff'
            rows.append(row)
        return rows

    def skin():
        rows = []
        for y in range(size):
            row = bytearray()
            for x in range(size):
                c = 0.84 + 0.16 * grain[y][x]
                colour = (c, c, c)
                colour = mix(colour, (0.78, 0.62, 0.86), smooth(0.58, 0.72, bruise[y][x]) * 0.7)
                colour = mix(colour, (0.5, 0.56, 0.4), smooth(0.6, 0.75, rot[y][x]))
                colour = mix(colour, (0.45, 0.1, 0.08), smooth(0.74, 0.8, blood[y][x]) * 0.8)
                vein = 1.0 - smooth(0.0, 0.02, abs(veins[y][x] - 0.5))
                colour = mix(colour, (0.55, 0.45, 0.62), vein * 0.6)
                row += bytes(int(255 * min(1.0, v)) for v in colour) + b'\xff'
            rows.append(row)
        return rows

    save_png(CLOTH_GRIME, size, size, cloth(True))
    save_png(CLOTH_WORN, size, size, cloth(False))
    save_png(SKIN_ROT, size, size, skin())


def zombie_clips(m):
    standing = (0, 0, HIPS_HEIGHT)
    m.clip('walk', 1.1, {
        ('Hips', 'translation'): [standing, (0, 0, HIPS_HEIGHT + 0.03), standing,
                                  (0, 0, HIPS_HEIGHT + 0.03), standing],
        ('Torso', 'rotation'): [(14, 5, 0), (12, 0, 4), (14, -5, 0), (12, 0, -4), (14, 5, 0)],
        # A sudden twitch of the head mid-stride.
        ('Head', 'rotation'): [(0.0, (12, -14, 0)), (0.27, (6, 0, 8)), (0.5, (12, 10, 0)),
                               (0.54, (28, -22, 16)), (0.64, (12, 14, 0)), (0.82, (6, 0, -8)),
                               (1.1, (12, -14, 0))],
        ('LegL', 'rotation'): [(-26, 0, 0), (0, 0, 0), (26, 0, 0), (0, 0, 0), (-26, 0, 0)],
        ('LegR', 'rotation'): [(26, 0, 0), (0, 0, 0), (-26, 0, 0), (0, 0, 0), (26, 0, 0)],
        ('ArmL', 'rotation'): [(-84, -6, 0), (-74, 0, 0), (-80, 6, 0), (-90, 0, 0), (-84, -6, 0)],
        ('ArmR', 'rotation'): [(-76, 6, 0), (-88, 0, 0), (-82, -6, 0), (-72, 0, 0), (-76, 6, 0)],
    })
    # Dragging a stiff right leg: it dips onto it, then heaves the good one
    # through.
    m.clip('limp', 1.3, {
        ('Hips', 'translation'): [(0.0, standing), (0.33, (0, 0, HIPS_HEIGHT + 0.03)),
                                  (0.65, (0, 0, HIPS_HEIGHT - 0.06)),
                                  (0.98, (0, 0, HIPS_HEIGHT - 0.02)), (1.3, standing)],
        ('Hips', 'rotation'): [(0.0, (0, 5, 0)), (0.65, (0, -9, 0)), (1.3, (0, 5, 0))],
        ('Torso', 'rotation'): [(0.0, (18, 6, 0)), (0.65, (14, -10, 6)), (1.3, (18, 6, 0))],
        ('Head', 'rotation'): [(0.0, (14, 18, 0)), (0.5, (10, 12, -6)), (0.56, (30, 30, 20)),
                               (0.7, (14, 22, 0)), (1.3, (14, 18, 0))],
        ('LegL', 'rotation'): [(0.0, (-30, 0, 0)), (0.65, (24, 0, 0)), (1.3, (-30, 0, 0))],
        ('LegR', 'rotation'): [(0.0, (10, 0, 6)), (0.65, (-4, 0, 6)), (1.3, (10, 0, 6))],
        ('ArmL', 'rotation'): [(0.0, (-30, 12, 0)), (0.65, (-12, 16, 0)), (1.3, (-30, 12, 0))],
        ('ArmR', 'rotation'): [(0.0, (-82, -4, 0)), (0.65, (-70, 4, 0)), (1.3, (-82, -4, 0))],
    })
    # Arms dangling, the whole body rolling side to side, the head lolling.
    m.clip('lurch', 1.0, {
        ('Hips', 'translation'): [(0.0, (0, 0.05, HIPS_HEIGHT)), (0.25, (0, 0, HIPS_HEIGHT + 0.03)),
                                  (0.5, (0, -0.05, HIPS_HEIGHT)), (0.75, (0, 0, HIPS_HEIGHT + 0.03)),
                                  (1.0, (0, 0.05, HIPS_HEIGHT))],
        ('Hips', 'rotation'): [(0.0, (0, -6, 0)), (0.5, (0, 6, 0)), (1.0, (0, -6, 0))],
        ('Torso', 'rotation'): [(0.0, (22, 14, 0)), (0.5, (22, -14, 0)), (1.0, (22, 14, 0))],
        ('Head', 'rotation'): [(0.0, (24, 26, 0)), (0.3, (16, 4, 0)), (0.5, (24, -26, 0)),
                               (0.78, (16, -4, 0)), (0.82, (36, 20, -18)), (1.0, (24, 26, 0))],
        ('LegL', 'rotation'): [(0.0, (-22, 0, 4)), (0.5, (22, 0, 4)), (1.0, (-22, 0, 4))],
        ('LegR', 'rotation'): [(0.0, (22, 0, -4)), (0.5, (-22, 0, -4)), (1.0, (22, 0, -4))],
        ('ArmL', 'rotation'): [(0.0, (-14, 10, 0)), (0.5, (-38, 4, 0)), (1.0, (-14, 10, 0))],
        ('ArmR', 'rotation'): [(0.0, (-38, -4, 0)), (0.5, (-14, -10, 0)), (1.0, (-38, -4, 0))],
    })
    m.clip('attack', 0.7, {
        ('Torso', 'rotation'): [(12, 0, 0), (-6, 0, 0), (32, 0, 0), (12, 0, 0)],
        ('Head', 'rotation'): [(10, 0, 0), (-10, 0, 0), (24, 0, 0), (10, 0, 0)],
        ('ArmL', 'rotation'): [(-80, 0, 0), (-160, -10, 0), (-30, 0, 0), (-80, 0, 0)],
        ('ArmR', 'rotation'): [(-80, 0, 0), (-150, 10, 0), (-40, 0, 0), (-80, 0, 0)],
        ('LegL', 'rotation'): [(-10, 0, 0), (-10, 0, 0), (-10, 0, 0), (-10, 0, 0)],
        ('LegR', 'rotation'): [(12, 0, 0), (12, 0, 0), (12, 0, 0), (12, 0, 0)],
    })
    # No legs: face down, dragging itself along by its arms.
    low = (0, 0, 0.22)
    m.clip('crawl', 1.4, {
        ('Hips', 'translation'): [low, (0, 0, 0.25), low, (0, 0, 0.25), low],
        ('Hips', 'rotation'): [(82, 4, 0), (80, 0, 0), (82, -4, 0), (80, 0, 0), (82, 4, 0)],
        ('Torso', 'rotation'): [(0, 0, 6), (4, 0, 0), (0, 0, -6), (4, 0, 0), (0, 0, 6)],
        ('Head', 'rotation'): [(-62, 0, 0), (-55, 0, 0), (-62, 0, 0), (-55, 0, 0), (-62, 0, 0)],
        ('ArmL', 'rotation'): [(-170, 0, 0), (-110, 0, 0), (-80, 0, 0), (-140, 0, 0), (-170, 0, 0)],
        ('ArmR', 'rotation'): [(-80, 0, 0), (-140, 0, 0), (-170, 0, 0), (-110, 0, 0), (-80, 0, 0)],
        ('LegL', 'rotation'): [(10, 0, 0), (14, 0, 0), (10, 0, 0), (14, 0, 0), (10, 0, 0)],
        ('LegR', 'rotation'): [(14, 0, 0), (10, 0, 0), (14, 0, 0), (10, 0, 0), (14, 0, 0)],
    })
    # Sprinting at its prey, head down, arms clawing ahead.
    m.clip('sprint', 0.5, {
        ('Hips', 'translation'): [standing, (0, 0, HIPS_HEIGHT + 0.06), standing,
                                  (0, 0, HIPS_HEIGHT + 0.06), standing],
        ('Torso', 'rotation'): [(30, 0, 6), (32, 0, 0), (30, 0, -6), (32, 0, 0), (30, 0, 6)],
        ('Head', 'rotation'): [(-10, 0, 0), (-6, 8, 0), (-10, 0, 0), (-6, -8, 0), (-10, 0, 0)],
        ('LegL', 'rotation'): [(-48, 0, 0), (0, 0, 0), (40, 0, 0), (0, 0, 0), (-48, 0, 0)],
        ('LegR', 'rotation'): [(40, 0, 0), (0, 0, 0), (-48, 0, 0), (0, 0, 0), (40, 0, 0)],
        ('ArmL', 'rotation'): [(-110, -8, 0), (-80, 0, 0), (-60, 8, 0), (-80, 0, 0), (-110, -8, 0)],
        ('ArmR', 'rotation'): [(-60, 8, 0), (-80, 0, 0), (-110, -8, 0), (-80, 0, 0), (-60, 8, 0)],
    })
    get_up_clips(m)
    die_clip(m)


def get_up_clips(m):
    """Knocked flat, getting back up: from its back (lying feet first along
    +X, as the hips tip back), or from its front (face down, head along +X).
    The game sets it down at its hips and blends in from where it lay."""
    standing = (0, 0, HIPS_HEIGHT)
    m.clip('getUpBack', 1.4, {
        ('Hips', 'translation'): [(0.0, (0, 0, 0.16)), (0.45, (0, 0, 0.22)),
                                  (0.9, (0.1, 0, 0.5)), (1.4, standing)],
        ('Hips', 'rotation'): [(0.0, (-88, 0, 0)), (0.45, (-40, 0, 0)), (0.9, (20, 0, 0)),
                               (1.4, (0, 0, 0))],
        ('Torso', 'rotation'): [(0.0, (0, 0, 0)), (0.45, (30, 0, 0)), (0.9, (30, 0, 0)),
                                (1.4, (14, 0, 0))],
        ('Head', 'rotation'): [(0.0, (-10, 0, 0)), (0.45, (15, 0, 0)), (1.4, (12, 0, 0))],
        ('LegL', 'rotation'): [(0.0, (0, 0, 0)), (0.45, (-48, 0, 0)), (0.9, (-60, 0, 0)),
                               (1.4, (0, 0, 0))],
        ('LegR', 'rotation'): [(0.0, (0, 0, 0)), (0.45, (-48, 0, 0)), (0.9, (10, 0, 0)),
                               (1.4, (0, 0, 0))],
        ('ArmL', 'rotation'): [(0.0, (0, 10, 0)), (0.45, (-40, 10, 0)), (0.9, (-60, 0, 0)),
                               (1.4, (-80, 0, 0))],
        ('ArmR', 'rotation'): [(0.0, (0, -10, 0)), (0.45, (-40, -10, 0)), (0.9, (-60, 0, 0)),
                               (1.4, (-80, 0, 0))],
    })
    m.clip('getUpFront', 1.4, {
        ('Hips', 'translation'): [(0.0, (0, 0, 0.16)), (0.45, (0, 0, 0.35)),
                                  (0.9, (0, 0, 0.55)), (1.4, standing)],
        ('Hips', 'rotation'): [(0.0, (88, 0, 0)), (0.45, (70, 0, 0)), (0.9, (35, 0, 0)),
                               (1.4, (0, 0, 0))],
        ('Torso', 'rotation'): [(0.0, (0, 0, 0)), (0.45, (-20, 0, 0)), (0.9, (-10, 0, 0)),
                                (1.4, (14, 0, 0))],
        ('Head', 'rotation'): [(0.0, (-60, 0, 0)), (0.45, (-40, 0, 0)), (1.4, (12, 0, 0))],
        ('LegL', 'rotation'): [(0.0, (0, 0, 0)), (0.45, (0, 0, 0)), (0.9, (-75, 0, 0)),
                               (1.4, (0, 0, 0))],
        ('LegR', 'rotation'): [(0.0, (0, 0, 0)), (0.45, (0, 0, 0)), (0.9, (0, 0, 0)),
                               (1.4, (0, 0, 0))],
        ('ArmL', 'rotation'): [(0.0, (-170, 0, 0)), (0.45, (-90, 0, 0)), (0.9, (-60, 0, 0)),
                               (1.4, (-80, 0, 0))],
        ('ArmR', 'rotation'): [(0.0, (-170, 0, 0)), (0.45, (-90, 0, 0)), (0.9, (-60, 0, 0)),
                               (1.4, (-80, 0, 0))],
    })


def die_clip(m):
    """Shot dead: knees give, then it falls back flat."""
    m.clip('die', 0.9, {
        ('Hips', 'translation'): [(0.0, (0, 0, HIPS_HEIGHT)), (0.3, (0, 0, 0.7)),
                                  (0.9, (-0.6, 0, 0.16))],
        ('Hips', 'rotation'): [(0.0, (0, 0, 0)), (0.3, (-20, 6, 0)), (0.9, (-88, 10, 0))],
        ('Torso', 'rotation'): [(0.0, (14, 0, 0)), (0.3, (30, 0, 0)), (0.9, (0, -6, 0))],
        ('Head', 'rotation'): [(0.0, (10, 0, 0)), (0.5, (-30, 20, 0)), (0.9, (-10, 40, 0))],
        ('ArmL', 'rotation'): [(0.0, (-80, 0, 0)), (0.9, (-170, -40, 0))],
        ('ArmR', 'rotation'): [(0.0, (-80, 0, 0)), (0.9, (-20, 50, 0))],
        ('LegL', 'rotation'): [(0.0, (0, 0, 0)), (0.3, (-50, 0, 0)), (0.9, (-80, 10, 0))],
        ('LegR', 'rotation'): [(0.0, (0, 0, 0)), (0.3, (-40, 0, 0)), (0.9, (-95, -8, 0))],
    })


def player_clips(m):
    die_clip(m)
    get_up_clips(m)
    standing = (0, 0, HIPS_HEIGHT)
    aim = [(-86, 0, 10), (-86, 0, 10)]
    m.clip('idle', 2.0, {
        ('Hips', 'translation'): [standing, (0, 0, HIPS_HEIGHT - 0.015), standing],
        ('Torso', 'rotation'): [(4, 0, 0), (6, 0, 0), (4, 0, 0)],
        ('ArmL', 'rotation'): [(-80, 0, -30), (-80, 0, -30)],
        ('ArmR', 'rotation'): aim,
    })
    m.clip('run', 0.6, {
        ('Hips', 'translation'): [standing, (0, 0, HIPS_HEIGHT + 0.05), standing,
                                  (0, 0, HIPS_HEIGHT + 0.05), standing],
        ('Torso', 'rotation'): [(10, 0, 3), (12, 0, 0), (10, 0, -3), (12, 0, 0), (10, 0, 3)],
        ('LegL', 'rotation'): [(-38, 0, 0), (0, 0, 0), (38, 0, 0), (0, 0, 0), (-38, 0, 0)],
        ('LegR', 'rotation'): [(38, 0, 0), (0, 0, 0), (-38, 0, 0), (0, 0, 0), (38, 0, 0)],
        ('ArmL', 'rotation'): [(-80, 0, -30), (-80, 0, -30)],
        ('ArmR', 'rotation'): aim,
    })


def gibs():
    """The parts a zombie comes apart into, each on its own about its middle,
    and a chunk of meat for what a blast leaves."""
    offsets = {'Head': (0, 0, -0.15), 'ArmL': (0, 0, 0.4), 'Leg': (0, 0, 0.42)}
    for part, offset in offsets.items():
        m = Model('gib' + part)
        parts = body_parts(m, zombie_look('civilian', 0))
        moved = [(size, tuple(c + o for c, o in zip(centre, offset)), material)
                 for size, centre, material in parts[part]]
        m.node(part, (0, 0, 0), moved)
        m.save('assets/models/gibs/' + {'ArmL': 'arm'}.get(part, part.lower()) + '.gltf')
    m = Model('gibChunk')
    flesh = m.material('Flesh', (0.45, 0.03, 0.03), 0.3)
    dark = m.material('Gore', (0.2, 0.01, 0.01), 0.25)
    m.node('Chunk', (0, 0, 0), [((0.16, 0.12, 0.1), (0, 0, 0), flesh),
                                ((0.08, 0.14, 0.06), (0.03, 0.02, 0.05), dark)])
    m.save('assets/models/gibs/chunk.gltf')


# A car: its body, and the parts a blast tears off it. Each part is its own
# node (name: where it sits on the car, its parts about that point by
# material, its mass in kg, whether it flies off), so the game can throw it.
# A sedan, +X its front: a body on four wheels, a glass cabin under a roof on
# slanted pillars, and the hood, trunk, front doors and bumpers that come off.
CAR_COLOURS = {'red': (0.32, 0.08, 0.06), 'blue': (0.08, 0.14, 0.3), 'white': (0.62, 0.62, 0.6)}


def _car_side(side):
    """The parts each side of the car has (side: 1 left, -1 right)."""
    y = 0.70 * side
    lean = -0.105 * side  # how far the cabin's side leans in, bottom to top
    return [
        ((0.08, 0.07, 0.5), (0.55, y, 1.03), 'Paint', {'shift': (-0.54, lean)}),   # A pillar
        ((0.09, 0.07, 0.5), (-0.35, y, 1.03), 'Paint', {'shift': (0.0, lean)}),    # B pillar
        ((0.34, 0.07, 0.5), (-1.04, y, 1.03), 'Paint', {'shift': (0.3, lean)}),    # C pillar
        ((0.05, 0.32, 0.13), (1.985, 0.58 * side, 0.64), 'Headlight', {}),
        ((0.05, 0.1, 0.06), (1.985, 0.79 * side, 0.62), 'Indicator', {}),
        ((0.05, 0.34, 0.13), (-1.985, 0.58 * side, 0.66), 'Taillight', {}),
    ]


def _car_door(side):
    """A front door, about its middle: the panel, its window, handle and
    mirror (side: 1 left, -1 right)."""
    return [((1.05, 0.04, 0.42), (0, 0, 0), 'Paint', {}),
            ((1.05, 0.03, 0.48), (-0.106, -0.08 * side, 0.46), 'Glass',
             {'top': (0.595, 1.0), 'shift': (-0.2125, -0.10 * side)}),
            ((0.12, 0.03, 0.03), (-0.32, 0.03 * side, 0.12), 'Chrome', {}),
            ((0.1, 0.16, 0.09), (0.45, 0.08 * side, 0.27), 'Paint', {}),
            ((0.01, 0.13, 0.07), (0.395, 0.09 * side, 0.27), 'Glass', {})]


def _car_bumper(end):
    """A bumper, about its middle (end: 1 front, -1 back)."""
    return [((0.16, 1.72, 0.18), (0, 0, 0), 'Chrome', {'top': (0.8, 0.97)}),
            ((0.12, 1.6, 0.06), (-0.02 * end, 0, -0.11), 'Trim', {}),
            ((0.02, 0.42, 0.11), (0.085 * end, 0, 0.02), 'Plate', {})]


def _car_wheel(side):
    """A wheel, about its hub: the tyre, the rim and its cap."""
    return [((0.68, 0.24, 0.68), (0, 0, 0), 'Tyre', {'cyl': 'y', 'sides': 14}),
            ((0.42, 0.26, 0.42), (0, 0.005 * side, 0), 'Hub', {'cyl': 'y', 'sides': 14}),
            ((0.14, 0.28, 0.14), (0, 0.01 * side, 0), 'Chrome', {'cyl': 'y', 'sides': 8})]


CAR_BODY = [
    ((3.7, 1.5, 0.12), (0, 0, 0.3), 'Trim', {}),                                     # underside
    ((4.0, 1.66, 0.44), (0, 0, 0.56), 'Paint', {'top': (0.985, 0.97)}),               # body
    ((1.7, 1.69, 0.1), (0, 0, 0.4), 'Trim', {}),                                      # sills
    ((1.7, 1.672, 0.035), (0, 0, 0.66), 'Trim', {}),                                  # side strip
    ((0.015, 1.668, 0.4), (-0.33, 0, 0.56), 'Trim', {}),                              # door seams
    ((0.015, 1.668, 0.4), (-0.87, 0, 0.56), 'Trim', {}),
    ((0.12, 1.69, 0.03), (-0.5, 0, 0.7), 'Chrome', {}),                               # back door handles
    ((2.14, 1.5, 0.5), (-0.31, 0, 1.03), 'Glass', {'top': (1.3 / 2.14, 0.86), 'shift': (-0.12, 0)}),
    ((1.38, 1.36, 0.06), (-0.37, 0, 1.3), 'Paint', {'top': (0.93, 0.93)}),            # roof
    ((0.04, 0.8, 0.16), (1.99, 0, 0.62), 'Trim', {}),                                 # grille
    ((0.04, 0.76, 0.1), (-1.985, 0, 0.66), 'Trim', {}),                               # tail panel
    ((0.22, 0.07, 0.07), (-1.98, 0.5, 0.33), 'Trim', {'cyl': 'x', 'sides': 8}),       # exhaust
] + [part for x in (1.3, -1.3) for part in (
    ((0.82, 1.672, 0.38), (x, 0, 0.53), 'Well', {}),                                  # wheel arch
    ((0.98, 1.70, 0.12), (x, 0, 0.72), 'Paint', {'top': (0.7, 0.99)}))                # its lip
] + _car_side(1) + _car_side(-1)

CAR_PARTS = {
    'Body': ((0, 0, 0), CAR_BODY, 900.0, False),
    'Hood': ((1.39, 0, 0.78), [((1.15, 1.6, 0.06), (0, 0, 0.03), 'Paint', {'top': (0.97, 0.96)})],
             18.0, True),
    'Trunk': ((-1.64, 0, 0.78), [((0.66, 1.6, 0.06), (0, 0, 0.03), 'Paint', {'top': (0.95, 0.96)})],
              14.0, True),
    'DoorL': ((0.2, 0.845, 0.56), _car_door(1), 25.0, True),
    'DoorR': ((0.2, -0.845, 0.56), _car_door(-1), 25.0, True),
    'BumperFront': ((2.06, 0, 0.44), _car_bumper(1), 10.0, True),
    'BumperBack': ((-2.06, 0, 0.44), _car_bumper(-1), 10.0, True),
    'WheelFL': ((1.3, 0.85, 0.34), _car_wheel(1), 20.0, True),
    'WheelFR': ((1.3, -0.85, 0.34), _car_wheel(-1), 20.0, True),
    'WheelRL': ((-1.3, 0.85, 0.34), _car_wheel(1), 20.0, True),
    'WheelRR': ((-1.3, -0.85, 0.34), _car_wheel(-1), 20.0, True),
}
# Where a car's lights sit (front corners), for its alarm.
CAR_LIGHTS = {'LightL': (2.08, 0.6, 0.62), 'LightR': (2.08, -0.6, 0.62)}

# A jerry can and a propane tank: their parts, about their feet.
GAS_CAN = [
    ((0.30, 0.17, 0.34), (0, 0, 0.18), 'Red', {'top': (0.96, 0.97)}),
    ((0.31, 0.175, 0.02), (0, 0, 0.03), 'RedDark', {}),
    ((0.26, 0.15, 0.04), (0, 0, 0.36), 'Red', {'top': (0.8, 0.8)}),
    ((0.17, 0.03, 0.03), (-0.04, 0, 0.425), 'Red', {}),
    ((0.03, 0.03, 0.05), (-0.11, 0, 0.39), 'Red', {}),
    ((0.03, 0.03, 0.05), (0.03, 0, 0.39), 'Red', {}),
    ((0.06, 0.06, 0.05), (0.1, 0, 0.4), 'Black', {'cyl': 'z', 'sides': 8}),
    ((0.07, 0.07, 0.025), (0.1, 0, 0.43), 'Black', {'cyl': 'z', 'sides': 8}),
] + [((0.03, 0.006, 0.26), (0, 0.087 * side, 0.18), 'RedDark', {'shift': (lean, 0)})
     for side in (1, -1) for lean in (0.2, -0.2)]                                     # the X pressed in

PROPANE = [
    ((0.32, 0.32, 0.09), (0, 0, 0.045), 'Tank', {'cyl': 'z', 'sides': 16}),           # foot ring
    ((0.36, 0.36, 0.6), (0, 0, 0.4), 'Tank', {'cyl': 'z', 'sides': 16}),
    ((0.365, 0.365, 0.14), (0, 0, 0.46), 'Label', {'cyl': 'z', 'sides': 16}),
    ((0.366, 0.366, 0.012), (0, 0, 0.66), 'Seam', {'cyl': 'z', 'sides': 16}),
    ((0.36, 0.36, 0.08), (0, 0, 0.74), 'Tank', {'cyl': 'z', 'sides': 16, 'top': (0.7, 0.7)}),
    ((0.25, 0.25, 0.03), (0, 0, 0.795), 'Tank', {'cyl': 'z', 'sides': 16, 'top': (0.6, 0.6)}),
    ((0.25, 0.25, 0.02), (0, 0, 0.815), 'Tank', {'cyl': 'z', 'sides': 16}),
    ((0.05, 0.05, 0.09), (0, 0, 0.86), 'Brass', {'cyl': 'z', 'sides': 8}),            # valve
    ((0.1, 0.1, 0.02), (0, 0, 0.92), 'Black', {'cyl': 'z', 'sides': 10}),
    ((0.06, 0.03, 0.03), (0.04, 0, 0.87), 'Brass', {}),
] + [((0.025, 0.09, 0.15),                                                            # the guard, a
      (0.115 * math.cos(math.radians(a)), 0.115 * math.sin(math.radians(a)), 0.885),  # gap each side
      'Tank', {'rot': (0, 0, a)}) for a in (45, 90, 135, 225, 270, 315)]

# A crate: planked, on a frame of corner posts, rails and braces.
CRATE = [((0.94, 0.94, 0.94), (0, 0, 0.5), 'Wood', {})] + [
    ((0.1, 0.1, 1.0), (x, y, 0.5), 'Frame', {}) for x in (-0.45, 0.45) for y in (-0.45, 0.45)
] + [part for z in (0.05, 0.95) for s in (-1, 1) for part in (
    ((0.8, 0.06, 0.1), (0, 0.47 * s, z), 'Frame', {}),
    ((0.06, 0.8, 0.1), (0.47 * s, 0, z), 'Frame', {}))
] + [part for s in (-1, 1) for part in (
    ((0.1, 0.05, 0.78), (0, 0.475 * s, 0.5), 'Frame', {'shift': (0.68 * s, 0)}),
    ((0.05, 0.1, 0.78), (0.475 * s, 0, 0.5), 'Frame', {'shift': (0, 0.68 * s)}))]

H, R = STREET_LIGHT_HEIGHT, STREET_LIGHT_REACH
# A street light, about its foot: a tapered pole on a concrete plinth, its arm
# (braced) out along +X to a lamp head glowing underneath.
STREET_LIGHT = [
    ((0.42, 0.42, 0.1), (0, 0, 0.05), 'Concrete', {}),
    ((0.3, 0.3, 0.45), (0, 0, 0.325), 'Pole', {'cyl': 'z', 'sides': 10, 'top': (0.6, 0.6)}),
    ((0.17, 0.17, H - 0.5), (0, 0, (H + 0.5) / 2), 'Pole', {'cyl': 'z', 'sides': 10, 'top': (0.65, 0.65)}),
    ((0.16, 0.16, 0.06), (0, 0, 2.6), 'Pole', {'cyl': 'z', 'sides': 10}),
    ((0.12, 0.12, 0.06), (0, 0, H + 0.02), 'Pole', {'cyl': 'z', 'sides': 10, 'top': (0.5, 0.5)}),
    ((R, 0.08, 0.07), (R / 2, 0, H - 0.1), 'Pole', {'cyl': 'x', 'sides': 8, 'top': (0.75, 0.75)}),
    ((0.04, 0.04, 0.55), (0.35, 0, H - 0.42), 'Pole', {'shift': (0.6, 0)}),
    ((0.66, 0.32, 0.16), (R, 0, H - 0.1), 'Housing', {'top': (0.85, 0.75)}),
    ((0.48, 0.22, 0.03), (R, 0, H - 0.19), 'Bulb', {}),
]

# Pictures props are painted with, multiplied over their colours.
PAINT_GRIME = 'assets/textures/props/paintGrime.png'
WOOD = 'assets/textures/props/wood.png'


def prop_textures():
    """Weathered paint (dirt, rust specks and scratches) and planked wood."""
    size = 256
    grain = fbm(size, 24, 71, 2)
    dirt = fbm(size, 4, 61)
    specks = fbm(size, 24, 67, 2)
    rows = []
    for y in range(size):
        row = []
        for x in range(size):
            c = 0.86 + 0.08 * grain[y][x]
            colour = (c, c, c)
            colour = mix(colour, (0.58, 0.52, 0.44), smooth(0.5, 0.75, dirt[y][x]) * 0.75)
            colour = mix(colour, (0.74, 0.55, 0.42), smooth(0.74, 0.8, specks[y][x]) * 0.55)
            row.append(list(colour))
        rows.append(row)
    rng = random.Random(83)
    for _ in range(60):
        x, y = rng.random() * size, rng.random() * size
        a = rng.random() * math.pi
        for step in range(rng.randint(6, 30)):
            px, py = int(x + math.cos(a) * step) % size, int(y + math.sin(a) * step) % size
            rows[py][px] = [min(1.0, v + 0.12) for v in rows[py][px]]
    save_png(PAINT_GRIME, size, size,
             [bytearray(b''.join(bytes(int(255 * v) for v in px) + b'\xff' for px in row))
              for row in rows])

    size = 128
    streaks = fbm(size, 8, 89, 2)
    wobble = fbm(size, 4, 97)
    plank_tone = [0.8 + 0.2 * random.Random(101 + i).random() for i in range(4)]
    rows = []
    for y in range(size):
        plank = y * 4 // size
        seam = 1.0 - smooth(0.0, 2.0, min(y % (size // 4), size // 4 - 1 - y % (size // 4)))
        row = bytearray()
        for x in range(size):
            lines = 0.5 + 0.5 * math.sin((y + wobble[y][x] * 18) * 1.7 + streaks[y][x] * 6)
            c = plank_tone[plank] * (0.9 + 0.1 * lines) * (1.0 - 0.6 * seam)
            row += bytes(int(255 * min(1.0, v)) for v in (c, c * 0.97, c * 0.92)) + b'\xff'
        rows.append(row)
    save_png(WOOD, size, size, rows)


def _shaped(m, name, parts, looks, at=(0, 0, 0), parent=None):
    """A node of `parts`, each material made from `looks` (name: (colour,
    roughness, metal[, glow[, texture]]))."""
    materials = {}
    for kind, look in looks.items():
        colour, rough, metal = look[:3]
        glow = look[3] if len(look) > 3 else None
        texture = look[4] if len(look) > 4 else None
        materials[kind] = m.material(kind, colour, rough, metal, glow, texture)
    return m.node(name, at, [(size, centre, materials[kind], opts)
                             for size, centre, kind, opts in parts], parent)


def arena_props():
    """Things to fight among: cars that blow apart, gas cans and propane
    tanks that blow up, crates and street lights."""
    prop_textures()
    for colour, paint in CAR_COLOURS.items():
        m = Model('car')
        looks = {'Paint': (paint, 0.5, 0.4, None, PAINT_GRIME),
                 'Glass': ((0.05, 0.07, 0.09), 0.08, 0.2),
                 'Tyre': ((0.05, 0.05, 0.05), 0.9, 0.0),
                 'Hub': ((0.4, 0.4, 0.42), 0.4, 0.8),
                 'Chrome': ((0.6, 0.6, 0.62), 0.2, 0.9),
                 'Trim': ((0.04, 0.04, 0.045), 0.6, 0.0),
                 'Well': ((0.015, 0.015, 0.015), 1.0, 0.0),
                 'Headlight': ((0.85, 0.83, 0.72), 0.15, 0.0),
                 'Indicator': ((0.7, 0.35, 0.05), 0.25, 0.0),
                 'Taillight': ((0.45, 0.03, 0.02), 0.25, 0.0),
                 'Plate': ((0.75, 0.72, 0.6), 0.6, 0.0, None, PAINT_GRIME)}
        car = m.node('Car')
        for name, (at, parts, _, _) in CAR_PARTS.items():
            used = {kind for _, _, kind, _ in parts}
            _shaped(m, name, parts, {k: v for k, v in looks.items() if k in used}, at, car)
        m.save('assets/models/car_%s.gltf' % colour)
    for name, parts, looks in (
            ('gasCan', GAS_CAN, {'Red': ((0.7, 0.06, 0.04), 0.5, 0.3, None, PAINT_GRIME),
                                 'RedDark': ((0.45, 0.04, 0.03), 0.5, 0.3, None, PAINT_GRIME),
                                 'Black': ((0.05, 0.05, 0.05), 0.7, 0.2)}),
            ('propane', PROPANE, {'Tank': ((0.8, 0.8, 0.78), 0.4, 0.5, None, PAINT_GRIME),
                                  'Label': ((0.55, 0.1, 0.06), 0.5, 0.2, None, PAINT_GRIME),
                                  'Seam': ((0.45, 0.45, 0.44), 0.5, 0.5),
                                  'Brass': ((0.7, 0.55, 0.2), 0.3, 0.9),
                                  'Black': ((0.05, 0.05, 0.05), 0.7, 0.2)}),
            ('crate', CRATE, {'Wood': ((0.38, 0.28, 0.17), 0.9, 0.0, None, WOOD),
                              'Frame': ((0.25, 0.17, 0.1), 0.9, 0.0, None, WOOD)}),
            ('streetLight', STREET_LIGHT, {
                'Concrete': ((0.42, 0.41, 0.39), 0.95, 0.0),
                'Pole': ((0.2, 0.21, 0.22), 0.6, 0.6, None, PAINT_GRIME),
                'Housing': ((0.26, 0.27, 0.28), 0.5, 0.5, None, PAINT_GRIME),
                'Bulb': ((1.0, 0.75, 0.45), 0.3, 0.0, (6.0, 3.4, 1.4))})):
        m = Model(name)
        _shaped(m, name[0].upper() + name[1:], parts, looks)
        m.save('assets/models/%s.gltf' % name)


# --- Guns ------------------------------------------------------------------

GUN_COLOURS = {
    # material: (colour, roughness, metalness)
    'Steel': ((0.13, 0.13, 0.14), 0.35, 0.85),
    'Black': ((0.05, 0.05, 0.055), 0.6, 0.3),
    'Wood': ((0.36, 0.2, 0.09), 0.75, 0.0),
    'Olive': ((0.22, 0.25, 0.15), 0.8, 0.1),
    'Glass': ((0.15, 0.35, 0.5), 0.1, 0.2),
}

# Each gun's boxes (size, centre, material), its barrel along +X and its top
# up +Z, the hand holding it at the origin, just above the grip.
GUNS = {
    'handgun': [
        ((0.22, 0.045, 0.055), (0.06, 0, 0.05), 'Steel'),      # slide
        ((0.2, 0.04, 0.03), (0.055, 0, 0.012), 'Black'),       # frame
        ((0.055, 0.038, 0.12), (-0.025, 0, -0.045), 'Black'),  # grip
        ((0.05, 0.012, 0.012), (0.03, 0, -0.012), 'Black'),    # guard
        ((0.012, 0.012, 0.012), (0.165, 0, 0.083), 'Steel'),   # sight
    ],
    'shotgun': [
        ((0.2, 0.06, 0.08), (0.02, 0, 0.04), 'Steel'),         # receiver
        ((0.62, 0.035, 0.035), (0.43, 0, 0.065), 'Steel'),     # barrel
        ((0.52, 0.03, 0.03), (0.38, 0, 0.03), 'Black'),        # tube
        ((0.18, 0.06, 0.055), (0.34, 0, 0.03), 'Wood'),        # pump
        ((0.06, 0.04, 0.1), (-0.06, 0, -0.03), 'Wood'),        # grip
        ((0.3, 0.05, 0.1), (-0.24, 0, 0.0), 'Wood'),           # stock
        ((0.06, 0.055, 0.15), (-0.37, 0, -0.01), 'Black'),     # butt pad
    ],
    'rifle': [
        ((0.32, 0.055, 0.085), (0.04, 0, 0.045), 'Olive'),     # receiver
        ((0.2, 0.06, 0.06), (0.3, 0, 0.05), 'Black'),          # handguard
        ((0.2, 0.025, 0.025), (0.5, 0, 0.055), 'Steel'),       # barrel
        ((0.04, 0.03, 0.04), (0.6, 0, 0.055), 'Black'),        # flash hider
        ((0.065, 0.04, 0.17), (0.09, 0, -0.07), 'Black'),      # magazine
        ((0.05, 0.04, 0.1), (-0.05, 0, -0.035), 'Black'),      # grip
        ((0.24, 0.045, 0.08), (-0.24, 0, 0.03), 'Olive'),      # stock
        ((0.1, 0.03, 0.035), (0.02, 0, 0.105), 'Black'),       # carry handle
    ],
    'sniper': [
        ((0.38, 0.06, 0.075), (0.06, 0, 0.04), 'Olive'),       # receiver
        ((0.72, 0.03, 0.03), (0.6, 0, 0.055), 'Steel'),        # barrel
        ((0.06, 0.045, 0.045), (0.98, 0, 0.055), 'Black'),     # brake
        ((0.32, 0.05, 0.05), (0.06, 0, 0.135), 'Black'),       # scope
        ((0.02, 0.045, 0.045), (0.225, 0, 0.135), 'Glass'),    # lens
        ((0.03, 0.02, 0.04), (-0.04, 0, 0.095), 'Black'),      # mounts
        ((0.03, 0.02, 0.04), (0.14, 0, 0.095), 'Black'),
        ((0.03, 0.07, 0.015), (-0.02, 0.04, 0.06), 'Steel'),   # bolt
        ((0.05, 0.04, 0.1), (-0.06, 0, -0.035), 'Olive'),      # grip
        ((0.36, 0.05, 0.11), (-0.3, 0, 0.02), 'Olive'),        # stock
        ((0.12, 0.035, 0.02), (-0.28, 0, 0.085), 'Olive'),     # cheek rest
    ],
    'smg': [
        ((0.26, 0.05, 0.08), (0.05, 0, 0.045), 'Black'),       # receiver
        ((0.1, 0.03, 0.03), (0.23, 0, 0.055), 'Steel'),        # barrel
        ((0.045, 0.035, 0.2), (0.1, 0, -0.085), 'Steel'),      # magazine
        ((0.05, 0.038, 0.1), (-0.04, 0, -0.035), 'Black'),     # grip
        ((0.2, 0.015, 0.015), (-0.17, 0, 0.07), 'Steel'),      # wire stock
        ((0.2, 0.015, 0.015), (-0.17, 0, 0.01), 'Steel'),
        ((0.015, 0.04, 0.08), (-0.27, 0, 0.04), 'Steel'),
    ],
    'lmg': [
        ((0.36, 0.07, 0.1), (0.04, 0, 0.045), 'Black'),        # receiver
        ((0.26, 0.07, 0.07), (0.34, 0, 0.05), 'Olive'),        # handguard
        ((0.3, 0.032, 0.032), (0.6, 0, 0.055), 'Steel'),       # barrel
        ((0.06, 0.04, 0.045), (0.76, 0, 0.055), 'Black'),      # flash hider
        ((0.13, 0.09, 0.13), (0.08, 0.05, -0.065), 'Olive'),   # ammo box
        ((0.05, 0.04, 0.1), (-0.05, 0, -0.035), 'Black'),      # grip
        ((0.26, 0.05, 0.1), (-0.27, 0, 0.03), 'Black'),        # stock
        ((0.14, 0.03, 0.03), (0.1, 0, 0.115), 'Black'),        # carry handle
        ((0.015, 0.015, 0.14), (0.58, 0.03, -0.02), 'Steel'),  # bipod
        ((0.015, 0.015, 0.14), (0.58, -0.03, -0.02), 'Steel'),
    ],
}


def gun_icon(name, parts, width=256, height=104, margin=8):
    """A gun's side, in pale bone on a dark outline: its boxes from the side
    (x along, z up), fitted to the picture."""
    lo_x = min(c[0] - s[0] / 2 for s, c, _ in parts)
    hi_x = max(c[0] + s[0] / 2 for s, c, _ in parts)
    lo_z = min(c[2] - s[2] / 2 for s, c, _ in parts)
    hi_z = max(c[2] + s[2] / 2 for s, c, _ in parts)
    scale = min((width - 2 * margin) / (hi_x - lo_x), (height - 2 * margin) / (hi_z - lo_z))
    ox = (width - (hi_x - lo_x) * scale) / 2
    oz = (height - (hi_z - lo_z) * scale) / 2
    shade = [[None] * width for _ in range(height)]
    for size, centre, material in sorted(parts, key=lambda p: p[1][1]):
        colour = GUN_COLOURS[material][0]
        # Pale, with the material showing through.
        tone = tuple(min(255, int(200 + 260 * c)) for c in colour)
        x0 = int(ox + (centre[0] - size[0] / 2 - lo_x) * scale)
        x1 = int(ox + (centre[0] + size[0] / 2 - lo_x) * scale)
        z0 = int(oz + (centre[2] - size[2] / 2 - lo_z) * scale)
        z1 = int(oz + (centre[2] + size[2] / 2 - lo_z) * scale)
        for row in range(max(z0, 0), min(z1 + 1, height)):
            for col in range(max(x0, 0), min(x1 + 1, width)):
                shade[height - 1 - row][col] = tone
    rgba = []
    for y in range(height):
        row = bytearray()
        for x in range(width):
            if shade[y][x]:
                row += bytes(shade[y][x]) + b'\xff'
            elif any(0 <= y + dy < height and 0 <= x + dx < width and shade[y + dy][x + dx]
                     for dy in (-3, 0, 3) for dx in (-3, 0, 3)):
                row += bytes((18, 10, 8, 230))
            else:
                row += bytes((0, 0, 0, 0))
        rgba.append(row)
    save_png('assets/textures/icons/%s.png' % name, width, height, rgba)


def infinity_icon(width=48, height=24):
    """An infinity sign, white, for the HUD's endless reserve (the font has none):
    a lemniscate traced thick, its alpha the stroke."""
    alpha = [[0.0] * width for _ in range(height)]
    for step in range(2000):
        a = 2 * math.pi * step / 2000
        d = 1 + math.sin(a) ** 2
        x = width / 2 + (width / 2 - 4) * math.cos(a) / d
        y = height / 2 + (width / 2 - 4) * math.sin(a) * math.cos(a) / d
        for py in range(int(y) - 3, int(y) + 4):
            for px in range(int(x) - 3, int(x) + 4):
                if 0 <= px < width and 0 <= py < height:
                    reach = math.hypot(px + 0.5 - x, py + 0.5 - y)
                    alpha[py][px] = max(alpha[py][px], min(1.0, max(0.0, 2.6 - reach)))
    rgba = [bytearray(b''.join(bytes((255, 255, 255, int(255 * v))) for v in row))
            for row in alpha]
    save_png('assets/textures/icons/infinity.png', width, height, rgba)


def fx_textures(size=64):
    """The pictures particles are drawn with, white (each effect tints its
    own): a wet drop, hard-edged, with a glint; a flame's wisp, a hot core
    frayed at its edges; and a soft, lumpy puff of smoke."""
    fray = tile_noise(size, 6, 71)
    lumps = fbm(size, 4, 83)

    def save(name, alpha_at, shade_at=lambda x, y: 1.0):
        rows = []
        for y in range(size):
            row = bytearray()
            for x in range(size):
                a = max(0.0, min(1.0, alpha_at(x, y)))
                s = max(0.0, min(1.0, shade_at(x, y)))
                row += bytes((int(255 * s), int(255 * s), int(255 * s), int(255 * a)))
            rows.append(row)
        save_png('assets/textures/fx/%s.png' % name, size, size, rows)

    def reach(x, y):
        return math.hypot((x + 0.5) / size - 0.5, (y + 0.5) / size - 0.5) * 2

    # A drop: solid to its edge, a darker rim and a pale glint up and left.
    save('drop', lambda x, y: (1.0 - reach(x, y)) * 12,
         lambda x, y: (0.72 + 0.28 * max(0.0, 1 - reach(x, y)) ** 0.5 +
                       0.35 * max(0.0, 1 - math.hypot((x + 0.5) / size - 0.36,
                                                      (y + 0.5) / size - 0.34) * 14)))
    # A flame's wisp: bright in the middle, its edge eaten ragged by noise.
    save('flame', lambda x, y: smooth(0.0, 0.55, 1.0 - reach(x, y) - 0.35 * (fray[y][x] - 0.5)),
         lambda x, y: 0.75 + 0.25 * (1 - reach(x, y)))
    # Smoke: a soft puff, lumpy, thin at its edges.
    save('smoke', lambda x, y: smooth(0.0, 0.7, 1.0 - reach(x, y)) * (0.55 + 0.45 * lumps[y][x]),
         lambda x, y: 0.8 + 0.2 * lumps[y][x])


def guns():
    """Each gun's model and its HUD icon."""
    for name, parts in GUNS.items():
        m = Model(name)
        boxes = [(size, centre, m.material(material, *GUN_COLOURS[material]))
                 for size, centre, material in parts]
        m.node(name.capitalize(), (0, 0, 0), boxes)
        m.save('assets/models/guns/%s.gltf' % name)
        gun_icon(name, parts)
    infinity_icon()


# --- The town --------------------------------------------------------------

# The town is square tiles, each a block with half a road down each of its
# sides: tiles side by side make the streets. A tile's ground is drawn from
# above, its middle the origin; every tile's roads, kerbs and walks are the
# same, so they meet whichever way a tile is turned.
TILE_SIZE = 48.0
TILE_TEXELS = 1024
ROAD_HALF = 4.0      # how far a tile's road reaches in from its edge
GUTTER, KERB, WALK = 0.3, 0.15, 1.75
INNER = TILE_SIZE / 2 - ROAD_HALF - GUTTER - KERB - WALK   # the block's half width
BLOCKS = ('carPark', 'petrol', 'park', 'yards', 'construction')


def coarse_noise(rnd, size, octaves):
    """Smooth value noise, about -1..1, `size` square: random grids from
    coarse to fine, each upsampled bilinearly and summed."""
    out = [[0.0] * size for _ in range(size)]
    amplitude, total = 1.0, 0.0
    for octave in range(octaves):
        cells = 4 << octave
        grid = [[rnd.uniform(-1, 1) for _ in range(cells + 1)] for _ in range(cells + 1)]
        step = cells / size
        for r in range(size):
            gy = r * step
            y0 = int(gy)
            fy = gy - y0
            row0, row1, line = grid[y0], grid[y0 + 1], out[r]
            for c in range(size):
                gx = c * step
                x0 = int(gx)
                fx = gx - x0
                top = row0[x0] + (row0[x0 + 1] - row0[x0]) * fx
                bottom = row1[x0] + (row1[x0 + 1] - row1[x0]) * fx
                line[c] += (top + (bottom - top) * fy) * amplitude
        total += amplitude
        amplitude *= 0.55
    return [[v / total for v in line] for line in out]


def edge_surface(x, y):
    """What the edge of every tile is at (x, y): 'road', 'gutter', 'kerb' or
    'walk'; None inside the block."""
    edge = TILE_SIZE / 2 - max(abs(x), abs(y))
    if edge < ROAD_HALF:
        return 'road'
    if edge < ROAD_HALF + GUTTER:
        return 'gutter'
    if edge < ROAD_HALF + GUTTER + KERB:
        return 'kerb'
    if edge < ROAD_HALF + GUTTER + KERB + WALK:
        return 'walk'
    return None


def block_surface(kind, x, y):
    """What a block of `kind` is at (x, y), inside its walks."""
    if kind == 'carPark':
        return 'lot'
    if kind == 'petrol':
        if 2.5 < x < 9.5 and 3.4 < abs(y) < 4.6:
            return 'island'
        return 'concrete'
    if kind == 'park':
        if abs(x) < 1.2 or abs(y) < 1.2:
            return 'path'
        return 'grass'
    if kind == 'yards':
        if 10.0 < abs(x) < 13.5 and abs(y) > 6.0 and (x > 0) == (y > 0):
            return 'drive'
        if 3.0 < abs(x) < 7.0 and 3.0 < abs(y) < 7.0:
            return 'patio'
        return 'lawn'
    return 'dirt'


SURFACES = {  # base colour (sRGB), grain, coarse mottle
    'road': ((84, 84, 86), 16, 14),
    'gutter': ((118, 115, 108), 10, 10),
    'kerb': ((150, 147, 140), 8, 8),
    'walk': ((132, 129, 122), 10, 12),
    'drive': ((124, 120, 112), 10, 14),
    'patio': ((138, 132, 122), 8, 10),
    'lawn': ((82, 80, 56), 14, 26),
    'lot': ((92, 92, 94), 16, 16),
    'concrete': ((136, 134, 128), 9, 14),
    'island': ((150, 147, 140), 8, 8),
    'grass': ((70, 82, 48), 16, 28),
    'path': ((128, 116, 96), 18, 12),
    'dirt': ((104, 88, 66), 18, 30),
}


class Ground:
    """A tile's ground picture being drawn: its surfaces, then marks on
    them."""

    def __init__(self, kind, seed):
        self.rnd = random.Random(seed)
        self.size = TILE_TEXELS
        self.metre = self.size / TILE_SIZE
        mottle = coarse_noise(self.rnd, 256, 5)
        shift = self.size // 256
        self.kinds, self.pixels = [], []
        for r in range(self.size):
            y = TILE_SIZE / 2 - (r + 0.5) / self.metre
            kinds_row, row = [], bytearray(self.size * 3)
            mrow = mottle[r // shift]
            for c in range(self.size):
                x = -TILE_SIZE / 2 + (c + 0.5) / self.metre
                surface = edge_surface(x, y) or block_surface(kind, x, y)
                kinds_row.append(surface)
                base, grain, coarse = SURFACES[surface]
                m = mrow[c // shift]
                v = self.rnd.uniform(-grain, grain) + m * coarse
                if surface in ('lawn', 'grass'):
                    tint = (v * 0.8, v, v * 0.5 - m * 8)
                elif surface == 'dirt':
                    tint = (v, v * 0.9, v * 0.75)
                else:
                    tint = (v, v, v)
                i = c * 3
                for k in range(3):
                    row[i + k] = max(0, min(255, int(base[k] + tint[k])))
            self.kinds.append(kinds_row)
            self.pixels.append(row)

    def world(self, c, r):
        return -TILE_SIZE / 2 + (c + 0.5) / self.metre, TILE_SIZE / 2 - (r + 0.5) / self.metre

    def texel(self, x, y):
        return int((x + TILE_SIZE / 2) * self.metre), int((TILE_SIZE / 2 - y) * self.metre)

    def shade(self, c, r, factor, only=None, add=(0, 0, 0)):
        if 0 <= c < self.size and 0 <= r < self.size and \
                (only is None or self.kinds[r][c] in only):
            row, i = self.pixels[r], c * 3
            for k in range(3):
                row[i + k] = max(0, min(255, int(row[i + k] * factor + add[k])))

    def paint(self, c, r, colour, wear, only):
        # A worn marking: patchy, the ground showing through.
        if self.rnd.random() < wear:
            return
        if 0 <= c < self.size and 0 <= r < self.size and self.kinds[r][c] in only:
            row, i = self.pixels[r], c * 3
            for k in range(3):
                row[i + k] = int(row[i + k] * 0.25 + colour[k] * 0.75)

    def rect(self, x0, x1, y0, y1, each):
        c0, r1 = self.texel(x0, y0)
        c1, r0 = self.texel(x1, y1)
        for r in range(max(r0, 0), min(r1 + 1, self.size)):
            for c in range(max(c0, 0), min(c1 + 1, self.size)):
                each(c, r)

    def sides(self, x0, x1, y0, y1, each):
        """A rect laid out along the +X side, and turned to each other side."""
        for turn in range(4):
            corners = [(x0, y0), (x1, y1)]
            for _ in range(turn):
                corners = [(-y, x) for x, y in corners]
            (ax, ay), (bx, by) = corners
            self.rect(min(ax, bx), max(ax, bx), min(ay, by), max(ay, by), each)

    def stain(self, x, y, radius, strength, only):
        c0, r0 = self.texel(x, y)
        reach = int(radius * self.metre * 1.4)
        for r in range(r0 - reach, r0 + reach):
            for c in range(c0 - reach, c0 + reach):
                d = math.hypot((c - c0) / 1.4, r - r0) / (radius * self.metre)
                if d < 1:
                    self.shade(c, r, 1 - strength * (1 - d) ** 1.5, only)

    def crack(self, x, y, heading, length, only):
        step = 0.6 / self.metre
        while length > 0:
            heading += self.rnd.uniform(-0.35, 0.35)
            x += math.cos(heading) * step
            y += math.sin(heading) * step
            c, r = self.texel(x, y)
            self.shade(c, r, 0.7, only)
            length -= step
            if self.rnd.random() < 0.004:
                self.crack(x, y, heading + self.rnd.choice((-1, 1)) * 0.9, length * 0.4, only)

    def save(self, relative):
        rgba = []
        for row in self.pixels:
            out = bytearray(self.size * 4)
            out[0::4], out[1::4], out[2::4] = row[0::3], row[1::3], row[2::3]
            out[3::4] = b'\xff' * self.size
            rgba.append(out)
        save_png(relative, self.size, self.size, rgba)


WHITE, YELLOW = (196, 194, 182), (196, 160, 62)
CROSSING = (150, 148, 140)  # crosswalks, worn greyer than fresh lines


def draw_streets(g):
    """The roads round a tile, the same on every side: the centre line on the
    tile's edge (its other half the next tile's), edge lines, crosswalks at
    the corners, slab joints, cracks, patches and oil."""
    half = TILE_SIZE / 2
    road = ('road',)
    # Slab joints and the kerb's edge, measured along each side from its
    # middle so they meet the next tile's.
    for r in range(g.size):
        for c in range(g.size):
            kind = g.kinds[r][c]
            if kind not in ('walk', 'kerb'):
                continue
            x, y = g.world(c, r)
            along = y if abs(x) > abs(y) else x
            if kind == 'walk' and (along % 1.5 < 0.03 or
                                   abs(half - max(abs(x), abs(y)) -
                                       (ROAD_HALF + GUTTER + KERB + WALK / 2)) < 0.015):
                g.shade(c, r, 0.72)
            elif kind == 'kerb' and along % 2.0 < 0.025:
                g.shade(c, r, 0.8)
    # The centre line, dashed the same from each side's middle out, stopping
    # short of the junctions.
    for at in (-12.0, -6.0, 0.0, 6.0, 12.0):
        g.sides(half - 0.08, half, at - 1.5, at + 1.5, lambda c, r: g.paint(c, r, YELLOW, 0.12, road))
    # Edge lines along each block.
    edge = half - ROAD_HALF + 0.35
    g.sides(edge, edge + 0.12, -half + ROAD_HALF + 2.5, half - ROAD_HALF - 2.5,
            lambda c, r: g.paint(c, r, WHITE, 0.35, road))
    # Crosswalks over each road at both its ends, stripes along the road from
    # the edge in (the next tile's stripes the rest).
    for end in (-1, 1):
        lo = sorted((end * (half - ROAD_HALF - 3.6), end * (half - ROAD_HALF - 0.6)))
        stripe = 0.25
        while stripe < ROAD_HALF - 0.3:
            g.sides(half - stripe - 0.45, half - stripe, lo[0], lo[1],
                    lambda c, r: g.paint(c, r, CROSSING, 0.12, road))
            stripe += 1.0
        g.sides(half - ROAD_HALF + 0.2, half - 0.2, end * (half - ROAD_HALF - 4.2) - 0.2,
                end * (half - ROAD_HALF - 4.2) + 0.2, lambda c, r: g.paint(c, r, CROSSING, 0.12, road))
    # Patches: dug up and filled, darker and smoother.
    rnd = g.rnd
    for _ in range(8):
        along, w = rnd.uniform(-22, 20), rnd.uniform(0.8, 3.0)
        across, h = rnd.uniform(half - 3.8, half - 1.2), rnd.uniform(0.6, 1.8)
        turn = rnd.randrange(4)
        corners = [(across, along), (across + h, along + w)]
        for _ in range(turn):
            corners = [(-y, x) for x, y in corners]
        (ax, ay), (bx, by) = corners
        x0, x1, y0, y1 = min(ax, bx), max(ax, bx), min(ay, by), max(ay, by)
        g.rect(x0, x1, y0, y1, lambda c, r: g.shade(c, r, 0.88, road))
        for ex in (x0, x1):
            g.rect(ex - 0.02, ex + 0.02, y0, y1, lambda c, r: g.shade(c, r, 0.72, road))
        for ey in (y0, y1):
            g.rect(x0, x1, ey - 0.02, ey + 0.02, lambda c, r: g.shade(c, r, 0.72, road))
    # Oil down the lanes, cracks in the road and the walks.
    for _ in range(18):
        across, along = rnd.uniform(half - 3.2, half - 1.0), rnd.uniform(-22, 22)
        x, y = [(across, along), (-along, across), (-across, -along), (along, -across)][rnd.randrange(4)]
        g.stain(x, y, rnd.uniform(0.25, 0.7), 0.35, road)
    for _ in range(40):
        across, along = rnd.uniform(half - 4, half), rnd.uniform(-24, 24)
        x, y = [(across, along), (-along, across), (-across, -along), (along, -across)][rnd.randrange(4)]
        g.crack(x, y, rnd.uniform(0, 6.3), rnd.uniform(0.8, 4.0), ('road', 'gutter'))
    for _ in range(40):
        across = half - ROAD_HALF - GUTTER - KERB - rnd.uniform(0.1, WALK)
        along = rnd.uniform(-20, 20)
        x, y = [(across, along), (-along, across), (-across, -along), (along, -across)][rnd.randrange(4)]
        g.crack(x, y, rnd.uniform(0, 6.3), rnd.uniform(0.3, 1.2), ('walk',))
    # A storm drain on each side.
    g.sides(half - ROAD_HALF - GUTTER, half - ROAD_HALF, -9.0, -8.1,
            lambda c, r: g.shade(c, r, 0.25 if (r // 3 + c // 3) % 2 else 0.55))


def draw_block(g, kind):
    """What's drawn on a block of `kind`, inside its walks."""
    rnd = g.rnd
    if kind == 'carPark':
        lot = ('lot',)
        for row in (-9.0, 9.0):
            for k in range(12):
                x = -15.6 + 2.6 * k
                g.rect(x - 0.06, x + 0.06, row - 2.5, row + 2.5, lambda c, r: g.paint(c, r, WHITE, 0.3, lot))
            back = row + (2.5 if row > 0 else -2.5)
            g.rect(-15.6, 13.0, back - 0.06, back + 0.06, lambda c, r: g.paint(c, r, WHITE, 0.3, lot))
        for _ in range(40):
            g.stain(rnd.uniform(-15, 13), rnd.choice((-9, 9)) + rnd.uniform(-1.2, 1.2),
                    rnd.uniform(0.2, 0.6), 0.4, lot)
        for _ in range(30):
            g.crack(rnd.uniform(-17, 17), rnd.uniform(-17, 17), rnd.uniform(0, 6.3),
                    rnd.uniform(0.8, 4.0), lot)
    elif kind == 'petrol':
        slab = ('concrete',)
        for r in range(g.size):
            for c in range(g.size):
                if g.kinds[r][c] == 'concrete':
                    x, y = g.world(c, r)
                    if x % 4.0 < 0.04 or y % 4.0 < 0.04:
                        g.shade(c, r, 0.78)
        for _ in range(30):
            g.stain(rnd.uniform(1, 11), rnd.choice((-1, 1)) * rnd.uniform(5, 8),
                    rnd.uniform(0.2, 0.7), 0.45, slab)
        for _ in range(20):
            g.crack(rnd.uniform(-17, 17), rnd.uniform(-17, 17), rnd.uniform(0, 6.3),
                    rnd.uniform(0.5, 2.5), slab)
    elif kind == 'park':
        for _ in range(14):
            g.stain(rnd.uniform(-17, 17), rnd.uniform(-17, 17), rnd.uniform(1.0, 2.5), 0.25, ('grass',))
    elif kind == 'yards':
        for _ in range(20):
            g.crack(rnd.uniform(-17, 17), rnd.uniform(-17, 17), rnd.uniform(0, 6.3),
                    rnd.uniform(0.3, 1.5), ('drive', 'patio'))
        for _ in range(10):
            g.stain(rnd.uniform(-17, 17), rnd.uniform(-17, 17), rnd.uniform(1.0, 2.2), 0.2, ('lawn',))
    else:
        dirt = ('dirt',)
        # Tyre tracks, crossing the site, and puddles.
        for _ in range(6):
            x, y, heading = rnd.uniform(-16, 16), rnd.uniform(-16, 16), rnd.uniform(0, 6.3)
            for step in range(400):
                heading += rnd.uniform(-0.02, 0.02)
                x += math.cos(heading) * 0.08
                y += math.sin(heading) * 0.08
                for offset in (-0.9, 0.9):
                    ox, oy = x - math.sin(heading) * offset, y + math.cos(heading) * offset
                    g.rect(ox - 0.15, ox + 0.15, oy - 0.15, oy + 0.15,
                           lambda c, r: g.shade(c, r, 0.9, dirt))
        for _ in range(8):
            g.stain(rnd.uniform(-16, 16), rnd.uniform(-16, 16), rnd.uniform(0.6, 1.6), 0.5, dirt)


def town_grounds():
    """Each kind of block's ground picture."""
    for index, kind in enumerate(BLOCKS):
        g = Ground(kind, 101 + index)
        draw_streets(g)
        draw_block(g, kind)
        g.save('assets/textures/blocks/%s.png' % kind)


# Props the town's blocks are furnished with: their parts about their feet
# (solid()'s), and the looks of their materials (colour, roughness, metal[,
# glow[, texture]]).
PUMP = [
    ((1.0, 0.6, 0.15), (0, 0, 0.075), 'Concrete', {}),
    ((0.8, 0.45, 1.5), (0, 0, 0.9), 'PumpRed', {}),
    ((0.85, 0.5, 0.25), (0, 0, 1.775), 'PumpWhite', {}),
    ((0.5, 0.01, 0.25), (0, 0.228, 1.38), 'Screen', {}),
    ((0.5, 0.01, 0.25), (0, -0.228, 1.38), 'Screen', {}),
    ((0.08, 0.12, 0.2), (0.3, 0.27, 1.0), 'Black', {}),
    ((0.08, 0.12, 0.2), (-0.3, -0.27, 1.0), 'Black', {}),
    ((0.04, 0.04, 0.7), (0.3, 0.3, 0.7), 'Black', {}),
    ((0.04, 0.04, 0.7), (-0.3, -0.3, 0.7), 'Black', {}),
]
KIOSK = [
    ((8.0, 10.0, 3.0), (0, 0, 1.5), 'Wall', {}),
    ((8.45, 10.45, 0.4), (0, 0, 2.95), 'Fascia', {}),
    ((8.3, 10.3, 0.2), (0, 0, 3.2), 'Roof', {}),
    ((0.05, 6.0, 1.4), (4.0, 0.8, 1.45), 'Glass', {}),
    ((0.05, 1.4, 2.1), (4.01, -3.4, 1.05), 'Glass', {}),
    ((1.2, 0.8, 0.6), (-2.0, 2.5, 3.6), 'Metal', {}),
    ((1.6, 0.02, 0.9), (-1.0, 5.01, 1.4), 'Metal', {}),
]
TREE = [
    ((0.35, 0.35, 2.8), (0, 0, 1.4), 'Bark', {'cyl': 'z', 'sides': 8, 'top': (0.7, 0.7)}),
    ((3.2, 3.0, 1.6), (0, 0, 3.4), 'Leaves', {'cyl': 'z', 'sides': 10, 'top': (0.65, 0.65)}),
    ((2.3, 2.2, 1.2), (0.2, -0.1, 4.6), 'Leaves', {'cyl': 'z', 'sides': 9, 'top': (0.4, 0.4)}),
    ((1.4, 1.4, 0.9), (-0.9, 0.6, 2.9), 'Leaves', {'cyl': 'z', 'sides': 8, 'top': (0.6, 0.6)}),
]
BUSH = [
    ((1.4, 1.2, 0.7), (0, 0, 0.35), 'Leaves', {'cyl': 'z', 'sides': 9, 'top': (0.75, 0.75)}),
    ((0.9, 0.9, 0.5), (0.15, -0.1, 0.85), 'Leaves', {'cyl': 'z', 'sides': 8, 'top': (0.5, 0.5)}),
]
BENCH = [
    ((1.6, 0.45, 0.05), (0, 0, 0.45), 'Wood', {}),
    ((1.6, 0.05, 0.4), (0, -0.22, 0.75), 'Wood', {'shift': (0, -0.08)}),
] + [((0.06, 0.45, 0.45), (x, 0, 0.225), 'Metal', {}) for x in (-0.7, 0.7)]
FENCE = [((0.1, 0.1, 1.3), (x, 0, 0.65), 'Fence', {}) for x in (-1.45, 1.45)] + \
    [((3.0, 0.05, 0.1), (0, -0.04, z), 'Fence', {}) for z in (0.3, 1.0)] + \
    [((0.14, 0.03, 1.2), (-1.35 + 0.18 * k, 0.0, 0.62 + 0.04 * (k % 2)), 'Board', {})
     for k in range(16)]
SHED = [
    ((2.4, 2.0, 2.0), (0, 0, 1.0), 'ShedWall', {}),
    ((2.7, 2.3, 0.6), (0, 0, 2.3), 'ShedRoof', {'top': (1.0, 0.08)}),
    ((0.05, 0.9, 1.7), (1.21, 0.3, 0.85), 'Door', {}),
    ((0.05, 0.5, 0.4), (1.21, -0.55, 1.35), 'Glass', {}),
]
BARRIER = [
    ((2.0, 0.6, 0.8), (0, 0, 0.4), 'Concrete', {'top': (1.0, 0.35)}),
] + [((0.25, 0.42, 0.25), (-0.75 + 0.5 * k, 0, 0.55), 'Stripe', {'top': (1.0, 0.6)})
     for k in range(4)]
CONE = [
    ((0.42, 0.42, 0.03), (0, 0, 0.015), 'Orange', {}),
    ((0.32, 0.32, 0.62), (0, 0, 0.34), 'Orange', {'cyl': 'z', 'sides': 10, 'top': (0.15, 0.15)}),
    ((0.25, 0.25, 0.1), (0, 0, 0.42), 'White', {'cyl': 'z', 'sides': 10, 'top': (0.82, 0.82)}),
]
SKIP = [
    ((3.0, 1.6, 1.2), (0, 0, 0.62), 'Skip', {'top': (1.08, 1.08)}),
    ((3.15, 1.7, 0.06), (0, 0, 1.22), 'Skip', {}),
    ((3.0, 1.62, 0.04), (0, 0, 1.18), 'Rubble', {}),
] + [((0.12, 1.75, 0.12), (x, 0, 0.1), 'Black', {}) for x in (-1.2, 1.2)]

PROP_LOOKS = {
    'pump': (PUMP, {'Concrete': ((0.42, 0.41, 0.39), 0.95, 0.0),
                    'PumpRed': ((0.55, 0.06, 0.04), 0.45, 0.3, None, PAINT_GRIME),
                    'PumpWhite': ((0.75, 0.74, 0.7), 0.5, 0.2, None, PAINT_GRIME),
                    'Screen': ((0.05, 0.12, 0.06), 0.2, 0.0, (0.15, 0.6, 0.25)),
                    'Black': ((0.04, 0.04, 0.04), 0.6, 0.2)}),
    'kiosk': (KIOSK, {'Wall': ((0.55, 0.5, 0.42), 0.9, 0.0, None, PAINT_GRIME),
                      'Fascia': ((0.5, 0.08, 0.05), 0.5, 0.2, None, PAINT_GRIME),
                      'Roof': ((0.16, 0.16, 0.17), 0.9, 0.0, None, PAINT_GRIME),
                      'Glass': ((0.05, 0.07, 0.09), 0.08, 0.2),
                      'Metal': ((0.4, 0.41, 0.42), 0.5, 0.6, None, PAINT_GRIME)}),
    'tree': (TREE, {'Bark': ((0.26, 0.19, 0.13), 0.95, 0.0, None, WOOD),
                    'Leaves': ((0.24, 0.3, 0.13), 0.9, 0.0, None, PAINT_GRIME)}),
    'bush': (BUSH, {'Leaves': ((0.22, 0.28, 0.12), 0.9, 0.0, None, PAINT_GRIME)}),
    'bench': (BENCH, {'Wood': ((0.38, 0.27, 0.16), 0.85, 0.0, None, WOOD),
                      'Metal': ((0.1, 0.1, 0.11), 0.5, 0.6)}),
    'fence': (FENCE, {'Fence': ((0.34, 0.3, 0.25), 0.9, 0.0, None, WOOD),
                      'Board': ((0.42, 0.37, 0.3), 0.9, 0.0, None, WOOD)}),
    'shed': (SHED, {'ShedWall': ((0.3, 0.36, 0.3), 0.8, 0.1, None, PAINT_GRIME),
                    'ShedRoof': ((0.2, 0.2, 0.21), 0.7, 0.4, None, PAINT_GRIME),
                    'Door': ((0.36, 0.3, 0.22), 0.8, 0.0, None, WOOD),
                    'Glass': ((0.05, 0.07, 0.09), 0.08, 0.2)}),
    'barrier': (BARRIER, {'Concrete': ((0.52, 0.51, 0.48), 0.95, 0.0, None, PAINT_GRIME),
                          'Stripe': ((0.6, 0.1, 0.07), 0.8, 0.0, None, PAINT_GRIME)}),
    'cone': (CONE, {'Orange': ((0.85, 0.3, 0.05), 0.6, 0.0, None, PAINT_GRIME),
                    'White': ((0.85, 0.85, 0.82), 0.4, 0.0)}),
    'skip': (SKIP, {'Skip': ((0.62, 0.45, 0.08), 0.6, 0.4, None, PAINT_GRIME),
                    'Rubble': ((0.2, 0.18, 0.16), 1.0, 0.0, None, PAINT_GRIME),
                    'Black': ((0.05, 0.05, 0.05), 0.7, 0.2)}),
}


def town_props():
    """The props the town's blocks are furnished with."""
    for name, (parts, looks) in PROP_LOOKS.items():
        m = Model(name)
        _shaped(m, name[0].upper() + name[1:], parts, looks)
        m.save('assets/models/town/%s.gltf' % name)


# --- Sounds ----------------------------------------------------------------

RATE = 22050


def save_wav(relative, samples):
    peak = max(1e-6, max(abs(s) for s in samples))
    scale = 0.9 / peak if peak > 0.9 else 1.0
    data = b''.join(struct.pack('<h', int(max(-1, min(1, s * scale)) * 32767)) for s in samples)
    path = os.path.join(ROOT, relative)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as out:
        out.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ')
        out.write(struct.pack('<IHHIIHH', 16, 1, 1, RATE, RATE * 2, 2, 16))
        out.write(b'data' + struct.pack('<I', len(data)) + data)


def lowpass(samples, amount):
    out, y = [], 0.0
    for s in samples:
        y += amount * (s - y)
        out.append(y)
    return out


def resonator(samples, frequency, q=12.0):
    """A two-pole band-pass, for a voice's formants."""
    w = 2 * math.pi * frequency / RATE
    r = 1 - w / q
    a1, a2 = 2 * r * math.cos(w), -r * r
    out, y1, y2 = [], 0.0, 0.0
    for s in samples:
        y = s * (1 - r) + a1 * y1 + a2 * y2
        out.append(y)
        y1, y2 = y, y1
    return out


def sounds():
    rnd = random.Random(13)
    noise = lambda n: [rnd.uniform(-1, 1) for _ in range(n)]
    n = lambda seconds: int(seconds * RATE)

    # Gunshots: a crack of noise over a low thump, each gun its own: how
    # long, how bright the crack, how fast it dies, the thump's pitch and how
    # fast that dies, and how loud each is.
    for name, (length, bright, fade, pitch, boom, crack_gain, boom_gain) in {
            'shot': (0.35, 0.55, 28, 62, 16, 0.9, 0.8),
            'shotgun': (0.7, 0.4, 11, 48, 8, 1.0, 1.0),
            'rifle': (0.4, 0.75, 34, 75, 20, 1.0, 0.6),
            'sniper': (1.1, 0.7, 9, 40, 6, 1.0, 0.95),
            'smg': (0.18, 0.6, 45, 85, 30, 0.8, 0.55)}.items():
        count = n(length)
        crack = lowpass(noise(count), bright)
        save_wav('assets/sounds/%s.wav' % name, [
            crack[i] * math.exp(-i / RATE * fade) * crack_gain +
            math.sin(2 * math.pi * pitch * i / RATE) * math.exp(-i / RATE * boom) * boom_gain
            for i in range(count)])

    # A reload: the magazine out, a beat, a new one in and the slide racked.
    count = n(0.55)
    clicks = [0.0] * count
    for at, pitch, gain in ((0.0, 1800, 0.7), (0.24, 1400, 0.8), (0.4, 2200, 0.9),
                            (0.45, 1600, 0.7)):
        start = int(at * RATE)
        for k in range(n(0.04)):
            if start + k < count:
                t = k / RATE
                clicks[start + k] += (math.sin(2 * math.pi * pitch * t) * 0.6 +
                                      rnd.uniform(-1, 1) * 0.5) * math.exp(-t * 140) * gain
    save_wav('assets/sounds/reload.wav', clicks)

    # A level up: a bright rising arpeggio.
    count = n(0.6)
    notes = (523.3, 659.3, 784.0, 1046.5)
    chime = []
    for i in range(count):
        t = i / RATE
        index = min(int(t / 0.09), len(notes) - 1)
        since = t - index * 0.09
        f = notes[index]
        chime.append((math.sin(2 * math.pi * f * t) * 0.6 + math.sin(4 * math.pi * f * t) * 0.2)
                     * math.exp(-since * 9) * (1 - t / 0.6))
    save_wav('assets/sounds/levelUp.wav', chime)

    # A blast: a hard crack, then a low rolling boom.
    count = n(1.4)
    boom = []
    low = 0.0
    for i in range(count):
        t = i / RATE
        low += (rnd.uniform(-1, 1) - low) * 0.04
        crack = rnd.uniform(-1, 1) * math.exp(-t * 40)
        boom.append((crack * 0.9 + low * 4.5 * math.exp(-t * 3.2) +
                     math.sin(2 * math.pi * 48 * t) * 0.5 * math.exp(-t * 4)) * 0.8)
    save_wav('assets/sounds/blast.wav', boom)

    # Wet impacts: dull noise in a few soft lumps.
    for name, length, lumps in (('splat', 0.3, 3), ('splatBig', 0.6, 6)):
        count = n(length)
        wet = lowpass(lowpass(noise(count), 0.18), 0.3)
        starts = sorted(rnd.uniform(0, length * 0.6) for _ in range(lumps))
        starts[0] = 0.0
        save_wav('assets/sounds/%s.wav' % name, [
            wet[i] * sum(math.exp(-max(0.0, i / RATE - s) * 22) if i / RATE >= s else 0.0
                         for s in starts) for i in range(count)])

    # Bone giving way: sparse cracks over wet noise.
    count = n(0.45)
    wet = lowpass(noise(count), 0.25)
    crackles = [0.0] * count
    for _ in range(18):
        at = rnd.randrange(0, int(count * 0.7))
        for k in range(160):
            if at + k < count:
                crackles[at + k] += rnd.uniform(-1, 1) * math.exp(-k / 25)
    save_wav('assets/sounds/crunch.wav', [
        (wet[i] * 0.5 + crackles[i]) * math.exp(-i / RATE * 6) for i in range(count)])

    # Groans: a buzzing low voice falling in pitch, through two formants.
    for index, (pitch, length, vowel) in enumerate(((92, 1.3, (420, 900)), (78, 1.6, (350, 750)),
                                                   (110, 1.1, (500, 1100)))):
        count = n(length)
        phase, buzz = 0.0, []
        for i in range(count):
            t = i / RATE
            f = pitch * (1.0 - 0.25 * t / length) * (1 + 0.04 * math.sin(2 * math.pi * 5.5 * t))
            phase += f / RATE
            buzz.append((phase % 1.0) * 2 - 1 + rnd.uniform(-0.3, 0.3))
        voice = [a + b for a, b in zip(resonator(buzz, vowel[0]), resonator(buzz, vowel[1], 9))]
        save_wav('assets/sounds/groan%d.wav' % (index + 1), [
            v * min(1.0, i / (RATE * 0.15)) * min(1.0, (count - i) / (RATE * 0.4))
            for i, v in enumerate(voice)])

    # The player hurt: a short grunt.
    count = n(0.25)
    phase, buzz = 0.0, []
    for i in range(count):
        phase += (150 - 200 * i / count) / RATE
        buzz.append((phase % 1.0) * 2 - 1)
    save_wav('assets/sounds/hurt.wav', [
        v * math.exp(-i / RATE * 9) for i, v in enumerate(resonator(buzz, 600, 6))])

    # A wave starting: a low horn.
    count = n(1.8)
    save_wav('assets/sounds/wave.wav', [
        sum(math.sin(2 * math.pi * 73.4 * h * i / RATE) / h for h in (1, 2, 3, 5)) *
        min(1.0, i / (RATE * 0.3)) * min(1.0, (count - i) / (RATE * 0.8))
        for i in range(count)])

    # A car alarm: a harsh square wail sweeping up and down, a second long
    # (the game sounds it again and again).
    count = n(1.0)
    phase, wail = 0.0, []
    for i in range(count):
        s = i / RATE
        phase += 2 * math.pi * (620 + 380 * abs(math.sin(math.pi * 2 * s))) / RATE
        wail.append((1.0 if math.sin(phase) > 0 else -1.0) * 0.35)
    save_wav('assets/sounds/alarm.wav', lowpass(wail, 0.35))

    # An upgrade picked: a bright ding.
    count = n(0.5)
    save_wav('assets/sounds/pick.wav', [
        (math.sin(2 * math.pi * 880 * i / RATE) + 0.5 * math.sin(2 * math.pi * 1320 * i / RATE)) *
        math.exp(-i / RATE * 7) for i in range(count)])

    # The music: a dread drone that loops, two detuned saws under a slow pulse.
    length = 16.0
    count = n(length)
    music, phases = [], [0.0, 0.0, 0.0]
    for i in range(count):
        t = i / RATE
        freqs = (55.0, 55.4, 82.4 if (t % 8) < 4 else 77.8)
        value = 0.0
        for k, f in enumerate(freqs):
            phases[k] += f / RATE
            value += (phases[k] % 1.0) * 2 - 1
        pulse = 0.55 + 0.45 * math.sin(2 * math.pi * t / 2.0) ** 8
        music.append(value * pulse)
    music = lowpass(lowpass(music, 0.06), 0.1)
    # Ends where it began, so the loop doesn't click.
    fade = n(0.05)
    for i in range(fade):
        music[i] *= i / fade
        music[-1 - i] *= i / fade
    save_wav('assets/music/dread.wav', music)


# --- Blood ------------------------------------------------------------------

BLOOD_SIZE = 256


def save_png(relative, width, height, rgba):
    """Writes 8-bit RGBA rows (one bytearray each) as a PNG."""
    def chunk(kind, data):
        return (struct.pack('>I', len(data)) + kind + data +
                struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff))
    raw = b''.join(b'\x00' + bytes(row) for row in rgba)
    png = (b'\x89PNG\r\n\x1a\n' +
           chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0)) +
           chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))
    path = os.path.join(ROOT, relative)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as out:
        out.write(png)


def splatter_blobs(seed):
    """A splash thrown along +x, as a shot throws it on the ground: a dense
    core near the left, a fan of drops that stretch and shrink the further
    they fly, and a few thin streaks. Metaballs (x, y, rx, ry, angle) in 0..1
    of the image."""
    rng = random.Random(seed)
    cx, cy = 0.24, 0.5
    blobs = [(cx, cy, 0.09, 0.11, 0.0)]
    for _ in range(10):
        a = rng.uniform(-1.3, 1.3)
        d = rng.uniform(0.02, 0.09)
        blobs.append((cx + math.cos(a) * d, cy + math.sin(a) * d,
                      rng.uniform(0.04, 0.07), rng.uniform(0.035, 0.06), a))
    for _ in range(110):
        a = rng.gauss(0.0, 0.42)
        d = 0.08 + (rng.random() ** 1.6) * 0.62
        r = max(0.005, 0.04 * (1.0 - d / 0.78) * rng.uniform(0.4, 1.3))
        x, y = cx + math.cos(a) * d, cy + math.sin(a) * d
        if 0.03 < x < 0.97 and 0.03 < y < 0.97:
            blobs.append((x, y, r * (1.2 + 2.5 * d), r, a))
    for _ in range(4):
        a = rng.gauss(0.0, 0.3)
        length = rng.uniform(0.3, 0.55)
        steps = 14
        for j in range(steps):
            t = (j + 1) / steps
            d = 0.07 + t * length
            blobs.append((cx + math.cos(a) * d, cy + math.sin(a) * d,
                          0.02, 0.011 * (1.0 - 0.6 * t), a))
    return blobs


def pool_blobs(seed, stretch=1.0, lobes=1, tongues=4):
    """A pool welled up from a body: an uneven body (`lobes` of them, run
    together, `stretch` times as long as wide), tongues where it ran further,
    and a drop or two beside it."""
    rng = random.Random(seed)
    blobs = []
    centres = []
    for i in range(lobes):
        a = rng.uniform(0, math.tau)
        d = 0.0 if lobes == 1 else rng.uniform(0.1, 0.16)
        centres.append((0.5 + math.cos(a) * d * stretch, 0.5 + math.sin(a) * d))
    for _ in range(12):
        cx, cy = rng.choice(centres)
        a = rng.uniform(0, math.tau)
        d = rng.uniform(0.0, 0.18) / lobes ** 0.5
        r = rng.uniform(0.07, 0.16) / lobes ** 0.35
        blobs.append((cx + math.cos(a) * d * stretch, cy + math.sin(a) * d,
                      r * stretch * rng.uniform(0.9, 1.2), r, rng.uniform(-0.3, 0.3)))
    for _ in range(tongues):
        a = rng.uniform(0, math.tau)
        d = rng.uniform(0.2, 0.28)
        blobs.append((0.5 + math.cos(a) * d * min(stretch, 1.6), 0.5 + math.sin(a) * d,
                      rng.uniform(0.05, 0.08), rng.uniform(0.03, 0.05), a))
    for _ in range(rng.randint(0, 4)):
        a = rng.uniform(0, math.tau)
        d = rng.uniform(0.36, 0.44)
        blobs.append((0.5 + math.cos(a) * d, 0.5 + math.sin(a) * d,
                      0.016, 0.016, 0.0))
    return fit(blobs)


def fit(blobs):
    """Shrinks blobs about the image's middle until they all lie inside it."""
    reach = max(max(abs(x - 0.5) + max(rx, ry), abs(y - 0.5) + max(rx, ry))
                for x, y, rx, ry, _ in blobs)
    k = min(1.0, 0.45 / reach)
    return [(0.5 + (x - 0.5) * k, 0.5 + (y - 0.5) * k, rx * k, ry * k, t)
            for x, y, rx, ry, t in blobs]


def smear_blobs(seed):
    """Blood dragged along +x by a body crawling over it: streaks side by
    side, uneven in length, and a few flecks."""
    rng = random.Random(seed)
    blobs = []
    for _ in range(rng.randint(9, 13)):
        y = 0.5 + rng.gauss(0.0, 0.06)
        length = rng.uniform(0.22, 0.4)
        x = 0.5 + rng.uniform(-0.08, 0.08)
        blobs.append((x, y, length, rng.uniform(0.015, 0.04), rng.uniform(-0.04, 0.04)))
    for _ in range(rng.randint(4, 9)):
        blobs.append((rng.uniform(0.15, 0.85), 0.5 + rng.gauss(0.0, 0.15),
                      rng.uniform(0.01, 0.025), rng.uniform(0.006, 0.012), 0.0))
    return fit(blobs)


def blood_texture(name, blobs):
    """A stain's shape: white, its alpha where it is (the stain layer it's
    stamped into makes its surface)."""
    n = BLOOD_SIZE
    # Metaballs with a compact kernel, (1 - q)^3 out to twice the radius
    # (stretched and turned): a lone blob's edge (the field at `threshold`)
    # is at its radii.
    threshold = 0.75 ** 3
    field = [[0.0] * n for _ in range(n)]
    for bx, by, rx, ry, angle in blobs:
        bx, by, rx, ry = bx * n, by * n, rx * n, ry * n
        c, sn = math.cos(angle), math.sin(angle)
        radius = 2.0 * max(rx, ry)
        for py in range(max(0, int(by - radius)), min(n, int(by + radius) + 2)):
            row = field[py]
            oy = py + 0.5 - by
            for px in range(max(0, int(bx - radius)), min(n, int(bx + radius) + 2)):
                ox = px + 0.5 - bx
                u = (ox * c + oy * sn) / (2.0 * rx)
                v = (-ox * sn + oy * c) / (2.0 * ry)
                q = u * u + v * v
                if q < 1.0:
                    row[px] += (1.0 - q) ** 3

    def at(qx, qy):
        return field[min(max(qy, 0), n - 1)][min(max(qx, 0), n - 1)]

    colour = []
    for py in range(n):
        row = bytearray()
        for px in range(n):
            # The edge, smoothed over a pixel from the field's slope there.
            gx = (at(px + 1, py) - at(px - 1, py)) * 0.5
            gy = (at(px, py + 1) - at(px, py - 1)) * 0.5
            edge = (field[py][px] - threshold) / max(math.hypot(gx, gy), 1e-6)
            alpha = max(0.0, min(1.0, edge + 0.5))
            row += bytes((255, 255, 255, int(round(255 * alpha))))
        colour.append(row)
    save_png('assets/textures/%s.png' % name, n, n, colour)


def blood():
    # Splashes a shot throws on the ground, pools under the dead and smears
    # dragged by the crawling: a few of each, so they don't repeat.
    for i, seed in enumerate((31, 47, 59)):
        blood_texture('bloodSplatter%d' % i, splatter_blobs(seed))
    pools = [dict(seed=77), dict(seed=83, tongues=6), dict(seed=91, stretch=1.6),
             dict(seed=101, lobes=2), dict(seed=113, stretch=1.3, lobes=2, tongues=2),
             dict(seed=127, lobes=3, tongues=3)]
    for i, shape in enumerate(pools):
        blood_texture('bloodPool%d' % i, pool_blobs(**shape))
    for i, seed in enumerate((131, 137, 149)):
        blood_texture('bloodSmear%d' % i, smear_blobs(seed))

def main():
    body_textures()
    fx_textures()
    for kind in ZOMBIE_KINDS:
        for i in range(len(ZOMBIE_LOOKS[kind])):
            m = build_body('%s%d' % (kind, i), zombie_look(kind, i))
            zombie_clips(m)
            m.save('assets/models/zombies/%s%d.gltf' % (kind, i))
    m = build_body('player', PLAYER_LOOK, hand=True)
    player_clips(m)
    m.save('assets/models/player.gltf')
    for name, look in RECRUIT_LOOKS.items():
        m = build_body(name, look, hand=True)
        player_clips(m)
        m.save('assets/models/survivors/%s.gltf' % name)
    gibs()
    arena_props()
    guns()
    town_grounds()
    town_props()
    sounds()
    blood()
    print('Made the art in', os.path.join(ROOT, 'assets'))


if __name__ == '__main__':
    main()
