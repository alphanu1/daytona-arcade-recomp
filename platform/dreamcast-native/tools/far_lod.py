#!/usr/bin/env python3
"""Far LOD (offline study, render only): a cheap untextured version of every far block of tools/far_blocks.py, and
what it saves in TA vertices. The arcade never draws these blocks (they lie beyond its 5x5 cell window), so they need
only look right; nothing here is read by gameplay and nothing here is loaded by the port yet.

A block's LOD:
  - one flat colour per face: the mean of the texels its UV area shows, palette entry times the
    binding's vertex colour, for the binding the game draws the face with (material header and the face's baked
    luma; a two-sided face takes the side its normal turns to the road). Solid bindings keep their colour.
  - shared vertices: corners are welded by position (no UVs left to split them), quads become two triangles.
  - simplified by edge collapse (quadric error, half-edge collapses onto existing corners) per cell, over the union
    of the cell's far blocks, so that block borders inside a cell move together. Errors are in screen pixels: a
    face's quadric is scaled by the focal length over the nearest distance a section that sees it has to it
    (far_visibility's per-face pixels say which sections see it). Faces no pose sees are scaled down (HIDDEN),
    faces with sky contact (far_visibility FAR_SKY_OUT) and their edges up (SKY), open borders and creases keep
    their outline (EDGE). Corners shared with another cell are never moved (the window may draw that cell whole).
  - long strips. A PVR flat-shaded triangle takes its colour from its last vertex, and a strip's triangle k ends at
    vertex k+2, so every triangle's colour is free whatever the strip order: vertex k+2 carries triangle k's colour.
  - faces no pose of the sections listing their block sees with DROP pixels or more (default 1: never seen) are
    left out; FAR_LOD_DROP=0 keeps them (simplified harder, HIDDEN).
  - one-sided faces whose back every pose of build/pvs/poses-drv-cC.txt (POSES) in the sections listing their block
    sees are left out too (FAR_LOD_BACK=0 keeps them): the renderer culls them.
  - punch-through faces (cutouts) whose texels are less than CUTOUT opaque stay as they are (textured, counted at
    their current cost); the others become flat like the rest.

usage:
  far_lod.py COURSE ASSETS SOURCE FVS_DIR OUT_DIR [pose ...]
    COURSE 0 Beginner, 1 Expert, 2 Advanced. ASSETS: the pack set with far blocks (world pack, DNV, DNF, DNT).
    SOURCE: the pack set far_visibility ran on (the face numbering of the .fvs files).
    FVS_DIR: cC-partK.fvs (pixels) and, optional, cC-skyK.fvs (sky contact) of tools/far_visibility.c.
    pose: route:record:view:yaw[:x0:y0:x1:y1] of build/pvs/poses-drv-cC.txt (POSES=path), full blocks and LOD side
    by side (far blocks only, or with the window's cells: FAR_LOD_CONTEXT=1), whole frames above and, enlarged
    below, the far geometry's area or the given box (logical 496x384 pixels), to
    OUT_DIR/cC-<route>-<record>-<view>-<yaw>[-ctx].png.
  Writes OUT_DIR/cC.json (per-section TA vertices, full and LOD) and prints a summary.
environment: FAR_LOD_ERROR (pixels, default 1.0: the aggressiveness), FAR_LOD_FROM (world units, default 0: a
  block nearer than this to the section's route records, or to the camera of a pose, keeps its full mesh), FAR_LOD_DROP (1), FAR_LOD_HIDDEN (0.1), FAR_LOD_SKY (8),
  FAR_LOD_EDGE (4), FAR_LOD_CREASE (degrees, 35), FAR_LOD_CUTOUT (0.8), FAR_LOD_CONTEXT=1 (previews also draw the
  window's cells, the same in both halves).
Output is ROM-derived: keep it under build/.
"""
import heapq
import json
import math
import os
import struct
import sys
from collections import defaultdict

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from far_blocks import Pack, face_count, face_indices  # noqa: E402

ERROR = float(os.environ.get('FAR_LOD_ERROR', 1.0))
HIDDEN = float(os.environ.get('FAR_LOD_HIDDEN', 0.1))
SKY = float(os.environ.get('FAR_LOD_SKY', 8.0))
EDGE = float(os.environ.get('FAR_LOD_EDGE', 4.0))
CREASE = math.cos(math.radians(float(os.environ.get('FAR_LOD_CREASE', 35.0))))
CUTOUT = float(os.environ.get('FAR_LOD_CUTOUT', 0.8))
GAMMA = float(os.environ.get('FAR_LOD_GAMMA', 1.0))
FROM = float(os.environ.get('FAR_LOD_FROM', 0))
DROP = int(os.environ.get('FAR_LOD_DROP', 1))
BACK = int(os.environ.get('FAR_LOD_BACK', 1))
CONTEXT = int(os.environ.get('FAR_LOD_CONTEXT', 0))
FOCAL = 320.0  # far_visibility's vertical focal length (logical 496x384 view)
WORLD = ['world', 'course1-world', 'course2-world']
SCENERY = ['scenery', 'course1', 'course2']
FAR = ['far', 'course1-far', 'course2-far']
NAMES = ['Beginner', 'Expert', 'Advanced']


# ---------------------------------------------------------------------------------------------- packs
def face_material(face):
    return struct.unpack_from('<H', face, 8)[0]


def face_attribute(face):
    return struct.unpack_from('<I', face, 12)[0]


def face_normal(face):
    return struct.unpack_from('<3f', face, 16)


def mesh_of(pack, instance):
    return struct.unpack_from('<I', pack.instances[instance], 0)[0]


def material_stage(pack, m):
    return struct.unpack_from('<I', pack.materials, 32 * m + 24)[0] & 0xff


def material_header(pack, m):
    return struct.unpack_from('<4H', pack.materials, 32 * m)


def read_far(path):
    d = open(path, 'rb').read()
    magic, size, slot, S, section, records, entries, _ = struct.unpack_from('<8I', d, 0)
    assert magic == 0x31464e44
    points = np.array(struct.unpack_from(f'<{3 * records}f', d, 32), dtype=np.float64).reshape(-1, 3)
    at = 32 + 12 * records
    starts = struct.unpack_from(f'<{S + 1}I', d, at)
    at += 4 * (S + 1)
    entry = struct.unpack_from(f'<{entries}H', d, at)
    return points, section, [list(entry[starts[s]:starts[s + 1]]) for s in range(S)]


def read_cells(path):
    d = open(path, 'rb').read()
    return [struct.unpack_from('<2H', d, 32 + 628 + 4 * c) for c in range(256)]


def read_fvs(directory, course, kind, faces, sections):
    out = np.zeros((faces, sections), dtype=np.uint8)
    found = False
    for k in range(16):
        path = os.path.join(directory, f'c{course}-{kind}{k}.fvs')
        if not os.path.exists(path):
            continue
        found = True
        d = open(path, 'rb').read()
        magic, F, first, end = struct.unpack_from('<4I', d, 0)
        assert magic == 0x32535646 and F == faces, (path, F, faces)
        for s in range(first, end):
            out[:, s] = np.frombuffer(d, np.uint8, F, 16 + (s - first) * F)
    return out if found else None


# ---------------------------------------------------------------------------------------------- materials
def twiddle_index(width, height):
    """tools/prepare_material_crops.py block_index for a whole image."""
    side = min(width, height)
    y, x = np.meshgrid(np.arange(height), np.arange(width), indexing='ij')
    index = (x // side + y // side) * side * side
    for bit in range(side.bit_length() - 1):
        index |= ((y >> bit) & 1) << (2 * bit)
        index |= ((x >> bit) & 1) << (2 * bit + 1)
    return index


class Materials:
    """DNT6 (tools/prepare_palette_materials.py): binding (header, luma) -> RGBA image or solid colour."""

    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        magic, size, R, B, payload, largest, P, flags = struct.unpack_from('<8I', d, 0)
        assert magic == 0x36544e44, hex(magic)
        at = 32
        self.res = [struct.unpack_from('<IIHHI', d, at + 16 * i) for i in range(R)]
        at += 16 * R
        self.bind = [struct.unpack_from('<4HHHI', d, at + 16 * i) for i in range(B)]
        at += 16 * B
        self.mod = struct.unpack_from(f'<{B}I', d, at)
        at += 4 * B
        self.pidx = d[at:at + B]
        at += (B + 3) & ~3
        self.pal = np.array(struct.unpack_from(f'<{16 * P}I', d, at), dtype=np.uint32).reshape(P, 16)
        self.find = {(b[:4], b[4]): i for i, b in enumerate(self.bind)}
        self.index_cache, self.image_cache = {}, {}

    def indices(self, r):
        if r not in self.index_cache:
            off, size, w, h, stored = self.res[r]
            magic, _, _, _, _, _, tw, th, mode = struct.unpack_from('<4sIBBBBHHI', self.d, off)
            assert magic == b'DcTx' and (tw, th) == (w, h) and (mode >> 27) & 7 == 5, (r, mode)
            at = off + 32
            if mode >> 31:  # mip chain, smallest first: lead-in 2 bytes, then 2x2 .. w/2 levels
                at += 2
                s = 2
                while s < w:
                    at += max(s * s, 2) // 2
                    s *= 2
            raw = np.frombuffer(self.d, np.uint8, w * h // 2, at)
            nib = np.empty(w * h, np.uint8)
            nib[0::2] = raw & 15
            nib[1::2] = raw >> 4
            self.index_cache[r] = nib[twiddle_index(w, h)]
        return self.index_cache[r]

    def colours(self, b):
        """16 RGBA entries (float 0..1) of a textured binding, modulated by its vertex colour."""
        pal = self.pal[self.pidx[b]]
        m = self.mod[b]
        rgba = np.stack([(pal >> 16) & 255, (pal >> 8) & 255, pal & 255, pal >> 24], -1).astype(np.float64) / 255
        mv = np.array([(m >> 16) & 255, (m >> 8) & 255, m & 255, 255], dtype=np.float64) / 255
        return rgba * mv

    def image(self, b, cutout=True):
        """(RGBA float image, crop origin) of a textured binding; None for a solid one. Alpha (entry 15 a hole) only
        for a cutout: the opaque list ignores it."""
        if not cutout:
            img = self.image(b)
            if img is None:
                return None
            if (b, 'opaque') not in self.image_cache:
                rgba = img[0].copy()
                rgba[..., 3] = 1.0
                self.image_cache[(b, 'opaque')] = (rgba, img[1])
            return self.image_cache[(b, 'opaque')]
        if b not in self.image_cache:
            hdr, luma, r, color = self.bind[b][:4], self.bind[b][4], self.bind[b][5], self.bind[b][6]
            if r == 65535:
                self.image_cache[b] = None
            else:
                origin = (0, 0) if color == 0xffffffff else (color & 65535, color >> 16)
                self.image_cache[b] = (self.colours(b)[self.indices(r)], origin)
        return self.image_cache[b]

    def solid(self, b):
        c = self.bind[b][6]
        return np.array([(c >> 16) & 255, (c >> 8) & 255, c & 255], dtype=np.float64) / 255


def face_binding(pack, mats, f, back=False):
    face = pack.faces[f]
    luma = face[31] if back else face[11]
    return mats.find.get((material_header(pack, face_material(face)), luma))


def is_cutout(pack, f):
    return material_stage(pack, face_material(pack.faces[f])) in (3, 4)


def mean_colour(mats, b, uv, area_weights, cutout):
    """Mean colour (0..1; averaged as the PVR's filters and the mip levels average, on the stored values, unless
    FAR_LOD_GAMMA says otherwise) and opaque share of a face's UV triangles."""
    img = mats.image(b, cutout)
    if img is None:
        return mats.solid(b), 1.0
    image, (ox, oy) = img
    h, w = image.shape[:2]
    n = 12
    a, bb = np.meshgrid(np.arange(n) + 0.5, np.arange(n) + 0.5, indexing='ij')
    keep = a + bb < n
    s, t = (a[keep] / n), (bb[keep] / n)
    total, weight, opaque, count = np.zeros(3), 0.0, 0.0, 0.0
    for (p0, p1, p2), wgt in zip(uv, area_weights):
        u = p0[0] + s * (p1[0] - p0[0]) + t * (p2[0] - p0[0])
        v = p0[1] + s * (p1[1] - p0[1]) + t * (p2[1] - p0[1])
        x = np.floor(u / 8.0 - ox).astype(np.int64) % w
        y = np.floor(v / 8.0 - oy).astype(np.int64) % h
        texel = image[y, x]
        on = texel[:, 3] > 0
        lin = texel[:, :3] ** GAMMA
        total += wgt * lin[on].sum(0) / len(u)
        weight += wgt * on.sum() / len(u)
        opaque += wgt * on.mean()
        count += wgt
    if weight <= 0:
        return np.array([0.5, 0.5, 0.5]), 0.0
    return (total / weight) ** (1 / GAMMA), opaque / max(count, 1e-12)


# ---------------------------------------------------------------------------------------------- course model
class Course:
    def __init__(self, course, assets, source, fvs_dir):
        self.course = course
        self.pack = Pack(open(os.path.join(assets, WORLD[course] + '.dnm'), 'rb').read())
        self.cells = read_cells(os.path.join(assets, SCENERY[course] + '.dnv'))
        self.points, self.section_records, self.lists = read_far(os.path.join(assets, FAR[course] + '.dnf'))
        self.mats = Materials(os.path.join(assets, WORLD[course] + '.dnt'))
        self.S = len(self.lists)
        pack = self.pack
        self.inst_cell = {}
        for c, (first, count) in enumerate(self.cells):
            for k in range(first, first + count):
                self.inst_cell[k] = c
        # far blocks: the meshes the lists name
        self.block_instances = sorted({i for l in self.lists for i in l})
        self.block_mesh = {i: mesh_of(pack, i) for i in self.block_instances}
        # faces drawn at level 0 (far_visibility's rule: a level-of-detail group draws its first range)
        self.level0 = np.ones(len(pack.faces), dtype=bool)
        for lod in pack.lods:
            first = struct.unpack_from('<I', lod, 0)[0]
            counts = struct.unpack_from('<3H', lod, 4)
            self.level0[first + counts[0]:first + sum(counts)] = False
        # block faces -> source faces (the .fvs numbering): same corners, UVs and face record
        src = Pack(open(os.path.join(source, WORLD[course] + '.dnm'), 'rb').read())
        self.src_faces = len(src.faces)

        def keys(p, meshes):
            out = {}
            for m in meshes:
                vf, vc, ff, fc = p.meshes[m][:4]
                for f in range(ff, ff + fc):
                    face = p.faces[f]
                    corner = b''.join(p.vertices[vf + i] for i in face_indices(face)[:face_count(face)])
                    out.setdefault(bytes(face[8:28]) + corner, []).append(f)
            return out
        src_keys = keys(src, range(len(src.meshes)))
        self.source_face = {}
        missing = 0
        for m in set(self.block_mesh.values()):
            for key, fs in keys(pack, [m]).items():
                got = src_keys.get(key)
                if not got:
                    missing += len(fs)
                    continue
                for j, f in enumerate(fs):
                    self.source_face[f] = got[min(j, len(got) - 1)]
        assert missing == 0, f'{missing} block faces not found in the source pack'
        self.section_eyes = None
        poses = os.environ.get('POSES', f'build/pvs/poses-drv-c{course}.txt')
        if os.path.exists(poses):
            eyes = [[] for _ in range(self.S)]
            for line in open(poses):
                v, window = view_of(line)
                eyes[nearest_section(self, v)].append(eye_of(v))
            self.section_eyes = [np.array(e).reshape(-1, 3) for e in eyes]
        self.pixels = read_fvs(fvs_dir, course, 'part', self.src_faces, self.S)
        self.sky = read_fvs(fvs_dir, course, 'sky', self.src_faces, self.S)
        assert self.pixels is not None, 'no .fvs parts'

    def corners(self, f, m):
        vf = self.pack.meshes[m][0]
        face = self.pack.faces[f]
        idx = face_indices(face)[:face_count(face)]
        return [struct.unpack_from('<3f', self.pack.vertices[vf + i], 0) for i in idx], \
            [struct.unpack_from('<2H', self.pack.vertices[vf + i], 12) for i in idx]

    def full_cost(self, m):
        """TA vertices and header runs of a block mesh as drawn today (level 0, strips as packed)."""
        vf, vc, ff, fc = self.pack.meshes[m][:4]
        sf, sc = self.pack.meshes[m][13], self.pack.meshes[m][14]
        in_strip = np.zeros(fc, dtype=bool)
        self.face_cost = getattr(self, 'face_cost', {})
        verts = 0
        for s in self.pack.strips[sf:sf + sc]:
            first, n, nv = s[0], s[1], s[2]
            if not self.level0[first]:
                continue
            in_strip[first - ff:first - ff + n] = True
            verts += nv
            for f in range(first, first + n):
                self.face_cost[f] = nv / n  # a strip's vertices shared out over its faces
        runs, last = 0, None
        for k in range(fc):
            f = ff + k
            if not self.level0[f]:
                continue
            if not in_strip[k]:
                verts += face_count(self.pack.faces[f])
                self.face_cost[f] = face_count(self.pack.faces[f])
            key = (face_material(self.pack.faces[f]), self.pack.faces[f][30])
            if key != last:
                runs += 1
                last = key
        return verts, runs


# ---------------------------------------------------------------------------------------------- simplification
def plane_quadric(p0, n):
    d = -float(np.dot(n, p0))
    v = np.array([n[0], n[1], n[2], d])
    return np.outer(v, v)


class Mesh:
    def __init__(self, positions, tris, weight, edge_weight, locked):
        self.p = np.asarray(positions, dtype=np.float64)
        self.t = [list(t) for t in tris]
        self.alive = [True] * len(tris)
        self.vt = defaultdict(set)  # vertex -> triangles
        for i, t in enumerate(self.t):
            for v in t:
                self.vt[v].add(i)
        self.locked = locked
        V = len(self.p)
        self.Q = np.zeros((V, 4, 4))
        self.normals = []
        for i, (a, b, c) in enumerate(self.t):
            n = np.cross(self.p[b] - self.p[a], self.p[c] - self.p[a])
            ln = np.linalg.norm(n)
            n = n / ln if ln > 0 else np.zeros(3)
            self.normals.append(n)
            K = plane_quadric(self.p[a], n) * weight[i] ** 2
            for v in (a, b, c):
                self.Q[v] += K
        # edges: open borders, creases and the edges of sky faces keep their place with planes through the edge,
        # perpendicular to the face
        edges = defaultdict(list)
        for i, (a, b, c) in enumerate(self.t):
            for e in ((a, b), (b, c), (c, a)):
                edges[(min(e), max(e))].append(i)
        self.border = set()
        for (a, b), ts in edges.items():
            if len(ts) > 2:  # non-manifold: do not touch
                self.locked[a] = self.locked[b] = True
                continue
            feature = 0.0
            if len(ts) == 1:
                self.border.add((a, b))
                feature = EDGE
            elif np.dot(self.normals[ts[0]], self.normals[ts[1]]) < CREASE:
                feature = EDGE
            sky = max(edge_weight[i] for i in ts)
            feature = max(feature, sky)
            if feature <= 0:
                continue
            d = self.p[b] - self.p[a]
            for i in ts:
                n = np.cross(d, self.normals[i])
                ln = np.linalg.norm(n)
                if ln <= 0:
                    continue
                K = plane_quadric(self.p[a], n / ln) * (weight[i] * feature) ** 2
                self.Q[a] += K
                self.Q[b] += K
        self.border_vertex = set()
        for a, b in self.border:
            self.border_vertex.add(a)
            self.border_vertex.add(b)

    def cost(self, u, v):
        q = self.Q[u] + self.Q[v]
        x = np.append(self.p[v], 1.0)
        return float(x @ q @ x)

    def neighbours(self, v):
        out = set()
        for i in self.vt[v]:
            out.update(self.t[i])
        out.discard(v)
        return out

    def valid(self, u, v):
        """Collapse u onto v."""
        if self.locked[u]:
            return False
        shared = self.vt[u] & self.vt[v]
        if not shared:
            return False
        if u in self.border_vertex and (min(u, v), max(u, v)) not in self.border:
            return False
        # link condition: the common neighbours are exactly the third corners of the shared triangles
        third = set()
        for i in shared:
            third.update(self.t[i])
        third -= {u, v}
        if (self.neighbours(u) & self.neighbours(v)) != third:
            return False
        for i in self.vt[u] - shared:
            t = [v if x == u else x for x in self.t[i]]
            n = np.cross(self.p[t[1]] - self.p[t[0]], self.p[t[2]] - self.p[t[0]])
            ln = np.linalg.norm(n)
            if ln <= 1e-12 or np.dot(n / ln, self.normals[i]) < 0.5:
                return False
        return True

    def collapse(self, u, v):
        for i in list(self.vt[u] & self.vt[v]):
            self.alive[i] = False
            for x in self.t[i]:
                self.vt[x].discard(i)
        for i in list(self.vt[u]):
            self.t[i] = [v if x == u else x for x in self.t[i]]
            self.vt[v].add(i)
        self.vt[u] = set()
        self.Q[v] += self.Q[u]
        for e in [e for e in self.border if u in e]:
            self.border.discard(e)
            a = v if e[0] == u else e[0]
            b = v if e[1] == u else e[1]
            if a != b:
                self.border.add((min(a, b), max(a, b)))
        if u in self.border_vertex:
            self.border_vertex.discard(u)
            self.border_vertex.add(v)

    def run(self, error):
        limit = error * error
        heap = []
        stamp = defaultdict(int)

        def push(u):
            if self.locked[u] or not self.vt[u]:
                return
            best = None
            for v in self.neighbours(u):
                c = self.cost(u, v)
                if best is None or c < best[0]:
                    best = (c, v)
            if best is not None and best[0] <= limit:
                heapq.heappush(heap, (best[0], u, best[1], stamp[u]))
        for u in range(len(self.p)):
            push(u)
        while heap:
            c, u, v, s = heapq.heappop(heap)
            if s != stamp[u] or not self.vt[u] or not self.vt[v]:
                continue
            if abs(self.cost(u, v) - c) > 1e-9 * max(1.0, c) or not self.valid(u, v):
                # try the next best target of u
                stamp[u] += 1
                options = sorted((self.cost(u, w), w) for w in self.neighbours(u) if w != v)
                for c2, w in options:
                    if c2 > limit:
                        break
                    if self.valid(u, w):
                        heapq.heappush(heap, (c2, u, w, stamp[u]))
                        break
                continue
            touched = self.neighbours(u) | {v}
            self.collapse(u, v)
            stamp[u] += 1
            for w in touched:
                stamp[w] += 1
                push(w)
        return [(i, self.t[i]) for i in range(len(self.t)) if self.alive[i]]


# ---------------------------------------------------------------------------------------------- strips
def stripify(tris, oriented=False):
    """Greedy strips over shared edges, with swaps: when no unused
    triangle shares the strip's last edge but one shares the edge of its last vertex and the one before the last
    two, the strip repeats that vertex (one vertex instead of the two a new strip costs; the triangle the repeat
    closes is the previous triangle drawn again, in its own colour). oriented: every triangle keeps its winding
    (strip triangle k is (s[k], s[k+1], s[k+2]) for even k, (s[k+1], s[k], s[k+2]) for odd k, as the PVR culls),
    so one-sided faces keep their culling, and there are no swaps: a swap's repeated triangle is the previous one
    with the other winding, which the PVR culls from the front and draws from behind (found in the world spans'
    host check, 28 November 2026: a far direct file built before that has such triangles).
    Returns (vertex ids, the triangle each strip triangle draws) per strip."""
    edges = defaultdict(list)
    for i, (a, b, c) in enumerate(tris):
        for e in ((a, b), (b, c), (c, a)):
            edges[frozenset(e)].append(i)
    free = [0] * len(tris)
    for ts in edges.values():
        for x in ts:
            free[x] += len(ts) - 1
    used = [False] * len(tris)

    def pick(edge, local):
        best = None
        for y in edges.get(edge, []):
            if not used[y] and y not in local and (best is None or free[y] < free[best]):
                best = y
        return best

    def same_winding(t, k, a, b, c):
        x = (a, b, c) if k % 2 == 0 else (b, a, c)
        return x in ((t[0], t[1], t[2]), (t[1], t[2], t[0]), (t[2], t[0], t[1]))

    def pick_oriented(edge, local, k, a, b):
        best = None
        for y in edges.get(edge, []):
            if used[y] or y in local or (best is not None and free[y] >= free[best]):
                continue
            third = [x for x in tris[y] if x not in edge]
            if len(third) == 1 and same_winding(tris[y], k, a, b, third[0]):
                best = y
        return best

    def walk(start, rotation, mark):
        seq, order = list(rotation), [start]
        local = {start}
        while True:
            k = len(seq) - 2  # strip position of the next triangle
            e = frozenset((seq[-2], seq[-1]))
            nxt = pick_oriented(e, local, k, seq[-2], seq[-1]) if oriented else pick(e, local)
            swap = False
            if nxt is None and not oriented:
                e = frozenset((seq[-3], seq[-1]))
                nxt = pick(e, local)
                swap = nxt is not None
            if nxt is None:
                break
            third = [x for x in tris[nxt] if x not in e]
            if len(third) != 1:
                break
            if swap:
                seq.append(seq[-3])
                order.append(order[-1])
            seq.append(third[0])
            order.append(nxt)
            local.add(nxt)
        if mark:
            for t in local:
                used[t] = True
                for e in ((tris[t][0], tris[t][1]), (tris[t][1], tris[t][2]), (tris[t][2], tris[t][0])):
                    for y in edges[frozenset(e)]:
                        free[y] -= 1
        return seq, order
    strips = []
    for t0 in sorted(range(len(tris)), key=lambda t: free[t]):
        if used[t0]:
            continue
        a, b, c = tris[t0]
        best = None
        for rot in ((a, b, c), (b, c, a), (c, a, b)):
            seq, order = walk(t0, rot, False)
            if best is None or len(set(order)) / len(seq) > len(set(best[1])) / best[2]:
                best = (rot, order, len(seq))
        strips.append(walk(t0, best[0], True))
    return strips


# ---------------------------------------------------------------------------------------------- the LOD
def build_lod(C, log=print):
    pack = C.pack
    S = C.S
    pts = C.points
    # sections each block instance is listed in
    listed_in = defaultdict(list)
    for s, l in enumerate(C.lists):
        for i in l:
            listed_in[i].append(s)
    # per block mesh: faces, and the cell
    mesh_cell, mesh_sections = {}, defaultdict(set)
    for i in C.block_instances:
        m = C.block_mesh[i]
        mesh_cell.setdefault(m, C.inst_cell[i])
        mesh_sections[m].update(listed_in[i])
    # route records of each section (for the viewing distance)
    sec_points = [pts[s * C.section_records:(s + 1) * C.section_records] for s in range(S)]
    # positions of every other cell (locked corners)
    pos_cells = defaultdict(set)
    for c, (first, count) in enumerate(C.cells):
        for k in range(first, first + count):
            m = mesh_of(pack, k)
            vf, vc = pack.meshes[m][:2]
            for v in range(vf, vf + vc):
                pos_cells[bytes(pack.vertices[v][:12])].add(c)
    by_cell = defaultdict(list)
    for m, c in mesh_cell.items():
        by_cell[c].append(m)
    result = {}  # mesh -> dict(full=(verts, runs), lod_verts, kept_verts, strips, tris...)
    colour_of = {}
    stats = dict(faces=0, flat=0, kept=0, tris_in=0, tris_out=0, missing_binding=0)
    for c in sorted(by_cell):
        positions, index = [], {}
        tris, tri_face, tri_mesh, weight, sky_w, tri_two = [], [], [], [], [], []
        kept = defaultdict(list)
        for m in sorted(by_cell[c]):
            vf, vc, ff, fc = pack.meshes[m][:4]
            secs = sorted(mesh_sections[m])
            for f in range(ff, ff + fc):
                if not C.level0[f]:
                    continue
                stats['faces'] += 1
                face = pack.faces[f]
                xyz, uv = C.corners(f, m)
                P = np.array(xyz, dtype=np.float64)
                src = C.source_face[f]
                px = C.pixels[src]
                seen = [s for s in secs if px[s] > 0] or secs
                centre = P.mean(0)
                radius = float(np.max(np.linalg.norm(P - centre, axis=1)))
                d = min(float(np.min(np.linalg.norm(sec_points[s] - centre, axis=1))) for s in seen)
                scale = FOCAL / max(d - radius, 1.0)
                if px[secs].max() < DROP:
                    stats['dropped'] = stats.get('dropped', 0) + 1
                    continue
                if BACK and C.section_eyes is not None and not face_attribute(face) & (1 << 17):
                    eyes = np.concatenate([C.section_eyes[s] for s in secs])
                    if len(eyes) and not (((P[2] - eyes) @ np.array(face_normal(face))) >= 0).any():
                        stats['back'] = stats.get('back', 0) + 1  # one-sided, its back to every pose: culled
                        continue
                if not (px[secs] > 0).any():
                    scale *= HIDDEN
                sky = SKY if C.sky is not None and (C.sky[src][secs] > 0).any() else 0.0
                # colour: the side the road sees for a two-sided face with two lumas
                back = False
                n = np.array(face_normal(face))
                if face_attribute(face) & (1 << 17) and face[31] != face[11]:
                    near = pts[np.argmin(np.linalg.norm(pts - centre, axis=1))]
                    back = float(np.dot(n, centre - near)) < 0  # the renderer's facing: n . (p - eye) >= 0
                b = face_binding(pack, C.mats, f, back)
                if b is None:
                    stats['missing_binding'] += 1
                    rgb, opaque = np.array([1.0, 0.0, 1.0]), 1.0
                else:
                    fan = [(0, k, k + 1) for k in range(1, len(xyz) - 1)]
                    areas = [np.linalg.norm(np.cross(P[j] - P[i], P[k] - P[i])) for i, j, k in fan]
                    rgb, opaque = mean_colour(C.mats, b, [(uv[i], uv[j], uv[k]) for i, j, k in fan], areas,
                                              is_cutout(pack, f))
                colour_of[f] = rgb
                if is_cutout(pack, f) and opaque < CUTOUT:
                    kept[m].append(f)
                    stats['kept'] += 1
                    continue
                stats['flat'] += 1
                ids = []
                for p in xyz:
                    key = struct.pack('<3f', *p)
                    if key not in index:
                        index[key] = len(positions)
                        positions.append(p)
                    ids.append(index[key])
                two = bool(face_attribute(face) & (1 << 17))
                for k in range(1, len(ids) - 1):
                    t = [ids[0], ids[k], ids[k + 1]]
                    if len(set(t)) < 3:
                        continue
                    # winding: the geometric normal on the side of the supplied one, so that one cull mode keeps
                    # the renderer's facing (front where n . (p - eye) >= 0) for every one-sided triangle
                    g = np.cross(P[k] - P[0], P[k + 1] - P[0])
                    if float(np.dot(g, n)) < 0:
                        t = [t[0], t[2], t[1]]
                    tris.append(t)
                    tri_two.append(two)
                    tri_face.append(f)
                    tri_mesh.append(m)
                    weight.append(scale)
                    sky_w.append(sky)
        locked = [len(pos_cells[struct.pack('<3f', *p)] - {c}) > 0 for p in positions]
        stats['tris_in'] += len(tris)
        stats['vertices'] = stats.get('vertices', 0) + len(positions)
        stats['locked'] = stats.get('locked', 0) + sum(locked)
        if tris:
            mesh = Mesh(positions, tris, weight, sky_w, locked)
            stats['border'] = stats.get('border', 0) + len(mesh.border_vertex - {i for i, x in enumerate(locked) if x})
            alive = mesh.run(ERROR)
        else:
            mesh, alive = None, []
        stats['tris_out'] += len(alive)
        per_mesh = defaultdict(list)
        for i, t in alive:
            per_mesh[tri_mesh[i]].append((t, tri_face[i], tri_two[i]))
        for m in by_cell[c]:
            full = C.full_cost(m)
            mt = per_mesh.get(m, [])
            strips, runs = [], 0
            for two in (False, True):  # one header culls (one-sided faces), one does not (two-sided)
                part = [(t, f) for t, f, x in mt if x == two]
                if part:
                    runs += 1
                    strips += [(seq, [part[k][1] for k in order], two)
                               for seq, order in stripify([t for t, f in part], oriented=not two)]
            lod_verts = sum(len(seq) for seq, faces, two in strips)
            kept_verts = sum(face_count(pack.faces[f]) for f in kept[m])
            result[m] = dict(full=full[0], full_runs=full[1], lod=lod_verts + kept_verts, lod_flat=lod_verts,
                             kept=kept_verts, lod_runs=runs + (1 if kept[m] else 0),
                             tris=len(mt), strips=len(strips),
                             geometry=(mesh.p if mesh is not None else None, strips),
                             kept_faces=kept[m])
    log(f'  faces {stats["faces"]}: flat {stats["flat"]}, cutouts kept textured {stats["kept"]}, never seen and left out '
        f'{stats.get("dropped", 0)}, back to every pose {stats.get("back", 0)}; '
        f'triangles {stats["tris_in"]} -> {stats["tris_out"]}; missing bindings {stats["missing_binding"]}')
    return result, colour_of, stats


def box_distance(C, m, points):
    b = np.array(C.pack.meshes[m][4:10], dtype=np.float64)
    points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
    return float(np.linalg.norm(points - np.clip(points, b[:3], b[3:]), axis=1).min())


def use_lod(C, m, points):
    """FROM: a block nearer than FROM world units (to its bounds) keeps its full mesh."""
    return FROM <= 0 or box_distance(C, m, points) >= FROM


def section_numbers(C, lod):
    full, low, full_h, low_h = [], [], [], []
    for s, l in enumerate(C.lists):
        ms = [C.block_mesh[i] for i in l]
        pts = C.points[s * C.section_records:(s + 1) * C.section_records]
        pick = [use_lod(C, m, pts) for m in ms]
        full.append(sum(lod[m]['full'] for m in ms))
        low.append(sum(lod[m]['lod'] if p else lod[m]['full'] for m, p in zip(ms, pick)))
        full_h.append(sum(lod[m]['full_runs'] for m in ms))
        low_h.append(sum(lod[m]['lod_runs'] if p else lod[m]['full_runs'] for m, p in zip(ms, pick)))
    return np.array(full), np.array(low), np.array(full_h), np.array(low_h)


def eye_of(v):
    return -np.array([v[0] * v[9] + v[1] * v[10] + v[2] * v[11], v[3] * v[9] + v[4] * v[10] + v[5] * v[11],
                      v[6] * v[9] + v[7] * v[10] + v[8] * v[11]])


def in_frustum(v, b):
    """far_visibility.c bounds_visible: some corner of the box in front of the near plane and inside each side."""
    corners = np.array([[b[3] if c & 1 else b[0], b[4] if c & 2 else b[1], b[5] if c & 4 else b[2]] for c in range(8)])
    q = to_view(v, corners)
    z = q[:, 2]
    return not ((z < 0.01).all() or (q[:, 0] < (0 - 248) / 310 * z).all() or (q[:, 0] > (496 - 248) / 310 * z).all()
                or (q[:, 1] > 176 / 320 * z).all() or (q[:, 1] < (176 - 384) / 320 * z).all())


def pose_numbers(C, lod, poses_path, every=1):
    """Per pose of build/pvs (its view and window): the far blocks the renderer would draw (listed for the camera's
    section, cell outside the window, bounds in the frustum) and their TA vertices: full = the faces that face the
    camera or are two-sided (the renderer rejects the rest before it writes a vertex; a strip's vertices shared out
    over its faces); lod = every LOD strip (TA culling comes after the vertices are sent); lod_cone = the strips with
    a triangle that faces the camera (what a per-strip side test would send)."""
    pack = C.pack
    pre = {}
    for m in set(C.block_mesh.values()):
        vf, vc, ff, fc = pack.meshes[m][:4]
        fs = [f for f in range(ff, ff + fc) if C.level0[f]]
        corner = np.array([C.corners(f, m)[0][2] for f in fs]).reshape(-1, 3)
        normal = np.array([face_normal(pack.faces[f]) for f in fs]).reshape(-1, 3)
        two = np.array([bool(face_attribute(pack.faces[f]) & (1 << 17)) for f in fs])
        cost = np.array([C.face_cost[f] for f in fs])
        P, strips = lod[m]['geometry']
        st = []
        for seq, faces, two_s in strips:
            if two_s or P is None:
                st.append((len(seq), None, None))
                continue
            a = np.array([seq[k + (k % 2)] for k in range(len(seq) - 2)])
            b = np.array([seq[k + 1 - (k % 2)] for k in range(len(seq) - 2)])
            c = np.array([seq[k + 2] for k in range(len(seq) - 2)])
            g = np.cross(P[b] - P[a], P[c] - P[a])
            st.append((len(seq), P[a], g))
        pre[m] = (corner, normal, two, cost, st, lod[m]['kept'], pack.meshes[m][4:10])
    if poses_path is None:
        return pre
    return np.array([pose_cost(C, pre, line) for n, line in enumerate(open(poses_path)) if not n % every])


def pose_cost(C, pre, line):
    if True:
        v, window = view_of(line)
        eye = eye_of(v)
        s = nearest_section(C, v)
        full = low = cone = 0.0
        for i in C.lists[s]:
            if window[C.inst_cell[i]]:
                continue
            corner, normal, two, cost, st, kept, bounds = pre[C.block_mesh[i]]
            if not in_frustum(v, bounds):
                continue
            front = ((corner - eye) * normal).sum(1) >= 0
            full += cost[front | two].sum()
            if not use_lod(C, C.block_mesh[i], eye):
                low += cost[front | two].sum()
                cone += cost[front | two].sum()
                continue
            low += kept
            cone += kept
            for nv, pa, g in st:
                low += nv
                if pa is None or (((pa - eye) * g).sum(1) >= 0).any():
                    cone += nv
        return full, low, cone


# ---------------------------------------------------------------------------------------------- preview
SCALE = 2
W, H = 496 * SCALE, 384 * SCALE
CX, CY, FX, FY = 248.0 * SCALE, 176.0 * SCALE, 310.0 * SCALE, 320.0 * SCALE
NEAR = 0.01
SKY_RGB = np.array([0.36, 0.55, 0.85])


class Raster:
    def __init__(self):
        self.rgb = np.tile(SKY_RGB, (H, W, 1))
        self.z = np.zeros((H, W))

    def tri(self, view_pts, colour=None, uv=None, image=None, bias=1.0):
        """view_pts: (3,3) view space; colour: rgb, or uv (3,2 texel units) + image (RGBA)."""
        # near clip (fan of the clipped polygon)
        poly = []
        for i in range(3):
            a, b = view_pts[i], view_pts[(i + 1) % 3]
            ua = uv[i] if uv is not None else None
            ub = uv[(i + 1) % 3] if uv is not None else None
            if a[2] >= NEAR:
                poly.append((a, ua))
            if (a[2] >= NEAR) != (b[2] >= NEAR):
                t = (NEAR - a[2]) / (b[2] - a[2])
                poly.append((a + t * (b - a), None if uv is None else ua + t * (ub - ua)))
        for k in range(1, len(poly) - 1):
            self._tri([poly[0], poly[k], poly[k + 1]], colour, image, bias)

    def _tri(self, poly, colour, image, bias):
        P = np.array([p for p, _ in poly])
        iz = 1.0 / P[:, 2]
        sx = CX + P[:, 0] * FX * iz
        sy = CY - P[:, 1] * FY * iz
        x0, x1 = max(0, int(np.floor(sx.min()))), min(W - 1, int(np.ceil(sx.max())))
        y0, y1 = max(0, int(np.floor(sy.min()))), min(H - 1, int(np.ceil(sy.max())))
        if x0 > x1 or y0 > y1:
            return
        area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0])
        if abs(area) < 1e-9:
            return
        yy, xx = np.mgrid[y0:y1 + 1, x0:x1 + 1]
        px, py = xx + 0.5, yy + 0.5
        w0 = ((sx[2] - sx[1]) * (py - sy[1]) - (sy[2] - sy[1]) * (px - sx[1])) / area
        w1 = ((sx[0] - sx[2]) * (py - sy[2]) - (sy[0] - sy[2]) * (px - sx[2])) / area
        w2 = 1 - w0 - w1
        inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if not inside.any():
            return
        d = (w0 * iz[0] + w1 * iz[1] + w2 * iz[2]) * bias
        zs = self.z[y0:y1 + 1, x0:x1 + 1]
        win = inside & (d > zs)
        if not win.any():
            return
        if image is None:
            col = colour
        else:
            UV = np.array([u for _, u in poly])
            uz = (w0 * UV[0, 0] * iz[0] + w1 * UV[1, 0] * iz[1] + w2 * UV[2, 0] * iz[2]) / (d / bias)
            vz = (w0 * UV[0, 1] * iz[0] + w1 * UV[1, 1] * iz[1] + w2 * UV[2, 1] * iz[2]) / (d / bias)
            h, w = image.shape[:2]
            tex = image[np.floor(vz).astype(np.int64) % h, np.floor(uz).astype(np.int64) % w]
            win &= tex[..., 3] > 0
            col = tex[..., :3][win]
        zs[win] = d[win]
        self.rgb[y0:y1 + 1, x0:x1 + 1][win] = col


def view_of(line):
    t = line.split()
    v = [struct.unpack('<f', struct.pack('<I', int(x, 16)))[0] for x in t[t.index('view') + 1:t.index('view') + 13]]
    w = [int(x, 16) for x in t[t.index('cells') + 1:]]
    window = np.zeros(256, dtype=bool)
    for k in range(8):
        for j in range(32):
            window[k * 32 + j] = (w[k] >> j) & 1
    return np.array(v), window


def to_view(v, p):
    p = np.asarray(p, dtype=np.float64)
    return np.stack([p[..., 0] * v[0] + p[..., 1] * v[3] + p[..., 2] * v[6] + v[9],
                     p[..., 0] * v[1] + p[..., 1] * v[4] + p[..., 2] * v[7] + v[10],
                     p[..., 0] * v[2] + p[..., 1] * v[5] + p[..., 2] * v[8] + v[11]], -1)


def draw_textured(C, R, v, m, faces=None):
    pack = C.pack
    vf, vc, ff, fc = pack.meshes[m][:4]
    eye = -np.array([v[0] * v[9] + v[1] * v[10] + v[2] * v[11], v[3] * v[9] + v[4] * v[10] + v[5] * v[11],
                     v[6] * v[9] + v[7] * v[10] + v[8] * v[11]])
    for f in (faces if faces is not None else range(ff, ff + fc)):
        if not C.level0[f]:
            continue
        face = pack.faces[f]
        xyz, uv = C.corners(f, m)
        n = np.array(face_normal(face))
        front = float(np.dot(n, np.array(xyz[2]) - eye)) >= 0  # sq_baked_binding: n . (corner 2 - eye)
        if not front and not face_attribute(face) & (1 << 17):
            continue
        b = face_binding(pack, C.mats, f, back=not front and face[31] != face[11] and bool(face_attribute(face) & (1 << 17)))
        if b is None:
            continue
        img = C.mats.image(b, is_cutout(pack, f))
        Pv = to_view(v, xyz)
        bias = 1.0 + face[30] / 1024.0
        for k in range(1, len(xyz) - 1):
            tri = Pv[[0, k, k + 1]]
            if img is None:
                R.tri(tri, colour=C.mats.solid(b), bias=bias)
            else:
                image, (ox, oy) = img
                U = np.array([[uv[i][0] / 8.0 - ox, uv[i][1] / 8.0 - oy] for i in (0, k, k + 1)])
                R.tri(tri, uv=U, image=image, bias=bias)


def draw_lod(C, R, v, m, lod, colour_of):
    P, strips = lod[m]['geometry']
    eye = -np.array([v[0] * v[9] + v[1] * v[10] + v[2] * v[11], v[3] * v[9] + v[4] * v[10] + v[5] * v[11],
                     v[6] * v[9] + v[7] * v[10] + v[8] * v[11]])
    if P is not None:
        Pv = to_view(v, P)
        for seq, faces, two in strips:
            for k in range(len(seq) - 2):
                # flat shading: triangle k takes the colour vertex k+2 carries, the colour of its face. Culling as
                # the PVR does it in a strip: odd triangles swap their first two corners.
                a, b, c = (seq[k], seq[k + 1], seq[k + 2]) if k % 2 == 0 else (seq[k + 1], seq[k], seq[k + 2])
                if not two:
                    g = np.cross(P[b] - P[a], P[c] - P[a])
                    if float(np.dot(g, P[a] - eye)) < 0:
                        continue
                R.tri(Pv[[a, b, c]], colour=colour_of[faces[k]])
    if lod[m]['kept_faces']:
        draw_textured(C, R, v, m, lod[m]['kept_faces'])


def nearest_section(C, v):
    cam = -np.array([v[0] * v[9] + v[1] * v[10] + v[2] * v[11], v[3] * v[9] + v[4] * v[10] + v[5] * v[11],
                     v[6] * v[9] + v[7] * v[10] + v[8] * v[11]])
    return int(np.argmin(((C.points - cam) ** 2).sum(1))) // C.section_records


def preview(C, lod, colour_of, line, path, pre, box=None):
    from PIL import Image, ImageDraw
    v, window = view_of(line)
    s = nearest_section(C, v)
    shown = [i for i in C.lists[s] if not window[C.inst_cell[i]]]
    halves, far = [], []
    for kind in ('full', 'lod'):
        R = Raster()
        for i in shown:  # far-only first: where far geometry lies (the crop)
            m = C.block_mesh[i]
            if kind == 'full' or not use_lod(C, m, eye_of(v)):
                draw_textured(C, R, v, m)
            else:
                draw_lod(C, R, v, m, lod, colour_of)
        far.append(np.abs(R.rgb - SKY_RGB).sum(-1) > 1e-6)
        if not CONTEXT:
            halves.append(R.rgb)
            continue
        R = Raster()
        for c in np.flatnonzero(window):
            first, count = C.cells[c]
            for k in range(first, first + count):
                draw_textured(C, R, v, mesh_of(C.pack, k))
        for i in shown:
            m = C.block_mesh[i]
            if kind == 'full' or not use_lod(C, m, eye_of(v)):
                draw_textured(C, R, v, m)
            else:
                draw_lod(C, R, v, m, lod, colour_of)
        halves.append(R.rgb)
    full_v, lod_v, cone_v = pose_cost(C, pre, line)
    # top: both whole frames (logical size); bottom: the part with far geometry, enlarged
    def pil(a):
        return Image.fromarray((np.clip(a, 0, 1) * 255).astype(np.uint8))
    small = [pil(h).resize((W // SCALE, H // SCALE), Image.BOX) for h in halves]
    ys, xs = np.nonzero(far[0] | far[-1])
    gap = 8
    pw = W // SCALE
    if box:
        x0, y0, x1, y1 = [int(b) * SCALE for b in box]
        ch = int(round((y1 - y0) * pw / (x1 - x0)))
        crops = [pil(h[y0:y1, x0:x1]).resize((pw, ch), Image.NEAREST if pw >= x1 - x0 else Image.BOX) for h in halves]
    elif len(xs):
        x0, x1 = max(0, xs.min() - 24), min(W, xs.max() + 25)
        y0, y1 = max(0, ys.min() - 24), min(H, ys.max() + 25)
        if (x1 - x0) * 3 < (y1 - y0) * 4:  # at least 4:3, around the middle of the content
            cx, half = (x0 + x1) // 2, (y1 - y0) * 2 // 3
            x0, x1 = max(0, cx - half), min(W, cx + half)
        ch = int(round((y1 - y0) * pw / (x1 - x0)))
        crops = [pil(h[y0:y1, x0:x1]).resize((pw, ch), Image.NEAREST if pw >= x1 - x0 else Image.BOX) for h in halves]
    else:
        crops, ch = [], 0
    out = Image.new('RGB', (2 * pw + gap, H // SCALE + (gap + ch if crops else 0)), (255, 255, 255))
    for k in range(2):
        out.paste(small[k], (k * (pw + gap), 0))
        if crops:
            out.paste(crops[k], (k * (pw + gap), H // SCALE + gap))
    d = ImageDraw.Draw(out)
    labels = (f'full blocks: {full_v:.0f} TA vertices', f'LOD {ERROR:g} px: {lod_v:.0f} ({cone_v:.0f} with strip test)')
    for k, text in enumerate(labels):
        x = k * (pw + gap) + 6
        d.text((x + 1, 5), text, fill=(0, 0, 0))
        d.text((x, 4), text, fill=(255, 255, 255))
    note = f'{NAMES[C.course]} section {s}, {len(shown)} far blocks outside the window'
    d.text((7, H // SCALE - 13), note, fill=(0, 0, 0))
    d.text((6, H // SCALE - 14), note, fill=(255, 255, 255))
    out.save(path)
    return dict(path=path, section=s, blocks=len(shown), full=float(full_v), lod=float(lod_v), lod_cone=float(cone_v))


# ---------------------------------------------------------------------------------------------- main
def main():
    course, assets, source, fvs_dir, out = int(sys.argv[1]), *sys.argv[2:6]
    poses = sys.argv[6:]
    os.makedirs(out, exist_ok=True)
    C = Course(course, assets, source, fvs_dir)
    print(f'{NAMES[course]} ({assets}): {len(C.block_instances)} far block instances, {C.S} sections, '
          f'sky contact {"yes" if C.sky is not None else "no"}; error {ERROR:g} px')
    lod, colour_of, stats = build_lod(C)
    full, low, full_h, low_h = section_numbers(C, lod)
    blocks_full = sum(lod[m]['full'] for m in set(C.block_mesh.values()))
    blocks_low = sum(lod[m]['lod'] for m in set(C.block_mesh.values()))
    print(f'  TA vertices per section: full mean {full.mean():.0f} peak {full.max()}; LOD mean {low.mean():.0f} '
          f'peak {low.max()} (x{low.sum() / max(1, full.sum()):.2f}); headers mean {full_h.mean():.0f} -> {low_h.mean():.0f}')
    print(f'  all blocks once: {blocks_full} -> {blocks_low} TA vertices')
    poses_path = os.environ.get('POSES', f'build/pvs/poses-drv-c{course}.txt')
    per_pose = pose_numbers(C, lod, poses_path, int(os.environ.get('FAR_LOD_EVERY', 1)))
    pp = {}
    for k, name in enumerate(('full', 'lod', 'lod_cone')):
        x = per_pose[:, k]
        pp[name] = dict(mean=float(x.mean()), p95=float(np.percentile(x, 95)), p99=float(np.percentile(x, 99)),
                        max=float(x.max()))
    print(f'  per pose ({len(per_pose)} poses; drawn blocks, facing faces): full mean {pp["full"]["mean"]:.0f} p95 '
          f'{pp["full"]["p95"]:.0f} max {pp["full"]["max"]:.0f}; LOD mean {pp["lod"]["mean"]:.0f} p95 '
          f'{pp["lod"]["p95"]:.0f} max {pp["lod"]["max"]:.0f}; LOD with a strip side test mean {pp["lod_cone"]["mean"]:.0f} '
          f'p95 {pp["lod_cone"]["p95"]:.0f} max {pp["lod_cone"]["max"]:.0f}')
    previews = []
    pre = pose_numbers(C, lod, None)
    if poses:
        lines = {}
        for line in open(poses_path):
            t = line.split()
            lines[(t[3], t[5], t[7], t[9])] = line
        for p in poses:
            r, rec, vw, yaw, *box = p.split(':')
            path = os.path.join(out, f'c{course}-{r}-{rec}-{vw}-{yaw}{"-ctx" if CONTEXT else ""}.png')
            previews.append(preview(C, lod, colour_of, lines[(r, rec, vw, yaw)], path, pre, box or None))
            print(f'  {path}: section {previews[-1]["section"]}, {previews[-1]["blocks"]} blocks, '
                  f'{previews[-1]["full"]:.0f} -> {previews[-1]["lod"]:.0f} ({previews[-1]["lod_cone"]:.0f}) TA vertices drawn')
    json.dump(dict(course=NAMES[course], assets=assets, error=ERROR, hidden=HIDDEN, sky=SKY, edge=EDGE, cutout=CUTOUT,
                   stats=stats, full=full.tolist(), lod=low.tolist(), full_headers=full_h.tolist(),
                   lod_headers=low_h.tolist(), per_pose=pp, blocks_full=blocks_full, blocks_lod=blocks_low, previews=previews),
              open(os.path.join(out, f'c{course}{os.environ.get("FAR_LOD_TAG", "")}.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
