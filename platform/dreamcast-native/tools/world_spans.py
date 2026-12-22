#!/usr/bin/env python3
"""World spans (render only): the cell meshes of the arcade's 5x5 window as one precomputed file per course (DNWS),
drawn by the far direct style of path (include/world_spans.h, make NATIVE_WORLD_SPANS=1) instead of as stream
batches. The window itself stays the arcade's (the scene still makes the cell instances; gameplay reads them); the
file only replaces how a cell mesh is drawn. The requirement is the same picture, not the same words: the same faces
visible with the same texture, colour and depth layer; the order inside a list is free.

Offline, per cell mesh (every face of the unsplit world pack's mesh the build's scenery stage draws):
  - the side: a one-sided face is drawn under a header with PVR culling (no CPU side test); a two-sided face with one
    binding under a header without culling; a two-sided face with two lumas as two culled faces, the back with the
    winding reversed and the back binding;
  - headers: (binding class, list, culling, depth layer), numbered over the whole file;
  - level of detail (Beginner's trees): the faces of a group's level are spans of their own, a span a header; the
    renderer picks the level with today's rule and state (sq_lod_select);
  - the other faces of a header are cut by position into clusters of at most FACES faces (the median of the longest
    axis), and a cluster of one-sided faces by normal direction into spans whose normals lie within CONE degrees of
    their mean (so that a span has a narrow cone the camera can be behind); a cluster's spans carry the cluster's
    bounds: one test for them all;
  - a span's strips: one binding a strip (one colour), far_lod's greedy strips, oriented for culled spans (even
    triangles clockwise on the screen, y down, when they face the camera);
  - per span its bounds and, for culled spans, a cone: unit axis a, apex p and cutoff c with every triangle's front
    normal within the cone and p behind every triangle's plane, so that (p - eye).a >= c |p - eye| says every
    triangle of the span shows its back: the span is skipped, otherwise sent and the PVR culls.
Live specular faces (Expert's glass and metal: their bindings change per frame, sq_live_update): each side of each
such face is a span of its own under a culled header; the renderer takes its binding of the frame (header, colour).
Meshes that stay on today's path: meshes that are not a cell's (world objects, clocks, reels).

DNWS (courseN-world.dws, world.dws for course 0), little-endian, tables 32-byte aligned (include/world_spans.h):
  header (64 bytes): u32 magic 'DNWS', size, slot, stage, flags (bit 0: indexed), pack meshes, pack faces, cells,
    headers, spans, lods, strips, vertices, stream bytes, pack vertices, clusters
  u16 per pack mesh: its cell record, 0xffff none
  cells (32 bytes): u32 first span, u16 opaque spans, u16 punch-through spans, u32 first lod record, u16 lod records,
    u16 mesh, u32 the mesh's first vertex, u32 its faces drawn here, u32 TA vertices of every span, u32 first cluster
  lods (16 bytes): u32 first span, u8 [3][2] spans of a level (opaque, punch-through), u16 the mesh's group, u32 0
  headers (8 bytes): far direct's (u16 binding, u8 list, u8 culling, u8 layer, u8 0, u16 0)
  clusters (24 bytes): f32 bounds[6]; a cell's plain spans take them in order, one for each span without bit 1
  spans (32 bytes): f32 apex[3], i16 axis[3] (units of 1/32767), i16 cutoff (the same units), u32 stream offset, u16
    header, u16 TA vertices, u16 strips, u16 flags (bit 0: has a cone; bit 1: the cluster of the span before it; bit
    2: a live specular face's side: the first two words are u32 its face in the mesh and u32 the side (0 front, 1
    back) instead of the apex; from bit 3: its cell)
  stream: far direct's strips (u16 vertices, u16 binding, u32 0, then the vertices: f32 x, y, z, u16 u, v; indexed:
    u16 mesh-local vertex of the world pack, padded to 4 bytes)

usage: world_spans.py COURSE ASSETS OUT [--faces]
  COURSE 0 Beginner, 1 Expert, 2 Advanced. ASSETS: the pack set (world pack, materials, scenery file). OUT: directory
  for the DNWS file, cC-spans.json (numbers) and, with --faces, cC-spans.dwf (host checks: per stream vertex the pack
  face of the triangle it closes).
environment: WORLD_SPANS_FACES (16), WORLD_SPANS_CONE (degrees, 10), WORLD_SPANS_INDEXED (0), WORLD_SPANS_STAGE (5),
  WORLD_SPANS_LIVE (1; 0: cell meshes with live specular faces stay on today's path).
Output is ROM-derived: keep it under build/.
"""
import json
import math
import os
import struct
import sys
from collections import defaultdict

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from far_blocks import Pack, face_count, face_indices  # noqa: E402
import far_lod as L  # noqa: E402

FACES = int(os.environ.get('WORLD_SPANS_FACES', 16))
CONE = float(os.environ.get('WORLD_SPANS_CONE', 10.0))
INDEXED = int(os.environ.get('WORLD_SPANS_INDEXED', 0))
STAGE = int(os.environ.get('WORLD_SPANS_STAGE', 5))
LIVE = int(os.environ.get('WORLD_SPANS_LIVE', 1))
SLIVER = 1e-4  # a triangle with less area than this times its longest edge squared is a line
COLOUR = int(os.environ.get('WORLD_SPANS_COLOUR', 0))  # 1: strips across bindings (a colour a vertex)
MAGIC = 0x53574e44  # 'DNWS'
NAME = ['world.dws', 'course1-world.dws', 'course2-world.dws']
KAPPA = -1.0  # sign of a front face's screen area (y down) against g . n: the view transform's handedness (far_direct.py)


def class_key(mats, b):
    h0, h1, h2, h3, luma, resource, color = mats.bind[b]
    return (h0, h1, h2, h3, resource, None if resource == 65535 else color, mats.pidx[b])


def live_material(pack, flags, mode, mat):
    diffuse, ambient, scale, control = struct.unpack_from('<3fI', pack.materials, 32 * mat + 8)
    return bool(flags & 16) and bool(mode & 1) and control != 0 and scale != 0.0 and ambient < 255.0


def mesh_units(pack, mats, m, flags=0):
    """The faces of mesh m as units: dict(face, back, binding, cull, list, layer, corners [(xyz, uv)], index
    [mesh-local vertex], live)."""
    vf, vc, ff, fc = pack.meshes[m][:4]
    mode = pack.meshes[m][10]
    units, skew = [], defaultdict(int)
    drawn = 0
    for f in range(ff, ff + fc):
        face = pack.faces[f]
        mat = L.face_material(face)
        hdr = L.material_header(pack, mat)
        attribute = L.face_attribute(face)
        if L.material_stage(pack, mat) > STAGE or not attribute & 0x300 or hdr[0] & 0x8000:
            continue
        drawn += 1
        n_c = face_count(face)
        idx = face_indices(face)[:n_c]
        xyz = [struct.unpack_from('<3f', pack.vertices[vf + i], 0) for i in idx]
        uv = [struct.unpack_from('<2H', pack.vertices[vf + i], 12) for i in idx]
        p = np.array(xyz, dtype=np.float64)
        n = np.array(L.face_normal(face), dtype=np.float64)
        two = bool(attribute & (1 << 17))
        front = L.face_binding(pack, mats, f)
        back = L.face_binding(pack, mats, f, back=True) if two else None
        if front is None or (two and back is None):
            raise SystemExit(f'face {f}: no binding')
        # Orientation: front-facing emission order clockwise on the screen. The CPU test draws the whole face when
        # the camera is in front of the supplied normal's plane; so each triangle is wound by the supplied normal.
        # A triangle of the face's fan with its corners in a line (its area below SLIVER of its longest edge
        # squared) has no side: wound with its quad it can turn the whole quad's winding. Such a quad is a triangle
        # with a fourth corner on an edge; it is fanned from that corner instead (the same surface in two real
        # triangles, and the corner stays a vertex of the mesh: no gap to the faces along that edge). Where no
        # corner gives two real triangles the line is left out. A quad whose two triangles wind against each other
        # (folded) becomes two triangles, each with its own winding.
        def fan_of(q):
            out = []
            for t in range(1, n_c - 1):
                gt = np.cross(q[t] - q[0], q[t + 1] - q[0])
                longest = max(norm3(q[t] - q[0]), norm3(q[t + 1] - q[0]),
                              norm3(q[t + 1] - q[t]))
                if norm3(gt) / 2 >= SLIVER * longest * longest:
                    out.append((t, KAPPA * dot3(gt, n) > 0))
            return out
        fan = fan_of(p)
        if n_c == 4 and len(fan) < 2:
            for turn in (1, 2, 3):
                rotated = [(k + turn) % 4 for k in range(4)]
                other = fan_of(p[rotated])
                if len(other) == 2 and other[0][1] == other[1][1]:
                    idx = tuple(idx[k] for k in rotated)
                    xyz = [xyz[k] for k in rotated]
                    uv = [uv[k] for k in rotated]
                    p = p[rotated]
                    fan = other
                    skew['refanned'] += 1
                    break
        skew['slivers'] += n_c - 2 - len(fan)
        if not fan:
            skew['faces_without_area'] += 1
            continue
        signs = [s for _, s in fan]
        pieces = []
        if len(fan) == n_c - 2 and (all(signs) or not any(signs)):
            order = list(range(n_c))
            if not signs[0]:
                order = [0] + order[1:][::-1]
            pieces.append(order)
        else:
            skew['folded'] += int(any(signs) and not all(signs))
            for t, s in fan:
                pieces.append([0, t, t + 1] if s else [0, t + 1, t])
        live = live_material(pack, flags, mode, mat)
        base = dict(face=f, list=int(((hdr[0] >> 13) & 3) == 3), layer=face[30], live=live)
        for order in pieces:
            corners = [(xyz[k], uv[k]) for k in order]
            index = [idx[k] for k in order]
            if live:
                # A live specular face: its bindings are the frame's (sq_live_update). One-sided: a culled unit;
                # two-sided: a culled unit a side, whatever the lumas of the load.
                units.append(dict(base, back=False, binding=front, cull=1, corners=corners, index=index))
                if two:
                    units.append(dict(base, back=True, binding=back, cull=1, corners=[corners[0]] + corners[1:][::-1],
                                      index=[index[0]] + index[1:][::-1]))
            elif not two:
                units.append(dict(base, back=False, binding=front, cull=1, corners=corners, index=index))
            elif back == front:
                units.append(dict(base, back=False, binding=front, cull=0, corners=corners, index=index))
            else:
                units.append(dict(base, back=False, binding=front, cull=1, corners=corners, index=index))
                units.append(dict(base, back=True, binding=back, cull=1, corners=[corners[0]] + corners[1:][::-1],
                                  index=[index[0]] + index[1:][::-1]))
        # how far the triangles' planes are from the supplied normal (the CPU test's plane): the picture's caveat
        ln = norm3(n)
        worst = 0.0
        for t, _ in fan:
            gt = np.cross(p[t] - p[0], p[t + 1] - p[0])
            lg = norm3(gt)
            if lg > 0 and ln > 0:
                worst = max(worst, math.degrees(math.acos(min(1.0, abs(dot3(gt, n)) / (lg * ln)))))
        if not two or back != front:
            skew['<1' if worst < 1 else '<5' if worst < 5 else '>=5'] += 1
    for u in units:
        u['header'] = (u['list'], class_key(mats, u['binding']), u['cull'], u['layer'])
    return units, skew, drawn



def dot3(a, b):
    """(a0 b0 + a1 b1) + a2 b2 in float64, each step rounded: not numpy's dot, whose rounding follows its BLAS
    (Accelerate in the numpy 2.4 wheels, OpenBLAS's fused sums elsewhere); expected.sha256 is of this order."""
    return (float(a[0])*float(b[0])+float(a[1])*float(b[1]))+float(a[2])*float(b[2])


def norm3(a):
    return math.sqrt(dot3(a, a))


def rows_dot(m, b):
    """dot3 of every row of an N x 3 array with b."""
    m = np.asarray(m, np.float64)
    return (m[:, 0]*float(b[0])+m[:, 1]*float(b[1]))+m[:, 2]*float(b[2])

def unit_normals(u):
    """Unit front normals of a culled unit's triangles (towards the side the camera sees them from)."""
    c = np.array([x[0] for x in u['corners']], dtype=np.float64)
    out = []
    for t in range(1, len(c) - 1):
        g = np.cross(c[t] - c[0], c[t + 1] - c[0])
        lg = norm3(g)
        if lg > 0:
            out.append((-KAPPA * g / lg, c[0]))
    return out


def cone_of(units):
    """(axis, apex, cutoff) or None: see the module text."""
    tris = [x for u in units for x in unit_normals(u)]
    if not tris:
        return None
    normals = np.array([t[0] for t in tris])
    axis = normals.sum(0)
    for _ in range(16):  # towards the smallest cone: step to the worst normal
        la = norm3(axis)
        if la <= 1e-9:
            return None
        axis = axis / la
        dp = rows_dot(normals, axis)
        worst = int(np.argmin(dp))
        axis = axis + 0.25 * (normals[worst] - axis * dp[worst])
    la = norm3(axis)
    if la <= 1e-9:
        return None
    axis = axis / la
    mindp = float(rows_dot(normals, axis).min())
    if mindp < 0.05:
        return None
    pts = np.array([x[0] for u in units for x in u['corners']], dtype=np.float64)
    centre = (pts.min(0) + pts.max(0)) / 2
    extent = float(np.abs(pts).max()) + 1.0
    s = max(dot3(n, centre - p) / dot3(n, axis) for n, p in tris)
    s += 1e-4 * extent / mindp  # float32 in the file and in the frame's arithmetic
    apex = centre - axis * s
    cutoff = math.sqrt(max(0.0, 1.0 - mindp * mindp)) + 2e-3
    if cutoff >= 0.999:
        return None
    return axis, apex, cutoff


def spread(units):
    """Degrees the units' triangle normals lie from their mean direction, at most."""
    normals = np.array([x[0] for u in units for x in unit_normals(u)])
    if not len(normals):
        return 0.0, None
    mean = normals.sum(0)
    lm = norm3(mean)
    if lm <= 1e-9:
        return 180.0, normals
    return math.degrees(math.acos(max(-1.0, min(1.0, float(rows_dot(normals, mean / lm).min()))))), normals


def by_normal(units):
    """Parts of a culled cluster whose triangle normals lie within CONE degrees of their mean."""
    if len(units) <= 1:
        return [units]
    angle, normals = spread(units)
    if angle <= CONE:
        return [units]
    means = []
    for u in units:
        ns = [x[0] for x in unit_normals(u)]
        means.append(np.mean(ns, 0) if ns else np.zeros(3))
    means = np.array(means)
    centred = means - means.mean(0)
    w, v = np.linalg.eigh(centred.T @ centred)
    key = rows_dot(centred, v[:, -1])
    order = np.argsort(key, kind='stable')
    sk = key[order]
    if not float(sk[-1] - sk[0]) > 1e-6:
        return [units]  # one direction a unit, yet apart inside the units (folded quads): no cone will do
    # the largest gap: a box's faces part by side
    gaps = [(sk[i] - sk[i - 1], -abs(i - len(units) / 2), i) for i in range(1, len(units))]
    at = max(gaps)[2]
    return by_normal([units[i] for i in order[:at]]) + by_normal([units[i] for i in order[at:]])


def by_position(units):
    if len(units) <= FACES:
        return [units]
    centres = np.array([np.mean([x[0] for x in u['corners']], 0) for u in units])
    axis = int(np.argmax(centres.max(0) - centres.min(0)))
    order = np.argsort(centres[:, axis], kind='stable')
    half = len(units) // 2
    return by_position([units[i] for i in order[:half]]) + by_position([units[i] for i in order[half:]])


def cut(units, culled):
    """One header's units as clusters by position (at most FACES faces: one bounds test), each as its spans by normal
    direction (culled ones: a cone a span)."""
    return [by_normal(cluster) if culled else [cluster] for cluster in by_position(units)]


def strips_of(units, oriented):
    """Strips of a span: (vertices [(xyz, uv)], binding, mesh-local indices, the face of each strip triangle)."""
    out = []
    parts = defaultdict(list)
    for u in units:
        parts[0 if COLOUR else u['binding']].append(u)
    for binding in sorted(parts):
        here = parts[binding]
        ids, index_of = {}, {}
        tris, owner = [], []
        for k, u in enumerate(here):
            vid = []
            for c, i in zip(u['corners'], u['index']):
                vid.append(ids.setdefault(c, len(ids)))
                index_of.setdefault(c, i)
            for t in range(1, len(vid) - 1):
                tris.append((vid[0], vid[t], vid[t + 1]))
                owner.append(k)
        rev = {v: c for c, v in ids.items()}
        for seq, order in L.stripify(tris, oriented=oriented):
            verts = [rev[v] for v in seq]
            out.append(dict(verts=verts, binding=here[owner[order[0]]]['binding'], index=[index_of[c] for c in verts],
                            faces=[here[owner[t]]['face'] for t in order],
                            bindings=[here[owner[t]]['binding'] for t in order]))
    return out


def make_span(units, header, cluster=None, same=False):
    """cluster: the units whose bounds the span carries (its position cluster's: one test for its spans)."""
    pts = np.array([x[0] for u in (cluster or units) for x in u['corners']], dtype=np.float64)
    strips = strips_of(units, header[2] == 1)
    cone = cone_of(units) if header[2] == 1 else None
    return dict(header=header, units=units, strips=strips, cone=cone, same=same,
                bounds=tuple(pts.min(0)) + tuple(pts.max(0)), vertices=sum(len(s['verts']) for s in strips),
                centre=tuple((pts.min(0) + pts.max(0)) / 2))


def f32_down(x):
    v = np.float32(x)
    return float(v if v <= x else np.nextafter(v, np.float32(-np.inf)))


def f32_up(x):
    v = np.float32(x)
    return float(v if v >= x else np.nextafter(v, np.float32(np.inf)))


def build(course, assets):
    pack = Pack(open(os.path.join(assets, L.WORLD[course] + '.dnm'), 'rb').read())
    mats = L.Materials(os.path.join(assets, L.WORLD[course] + '.dnt'))
    cells = L.read_cells(os.path.join(assets, L.SCENERY[course] + '.dnv'))
    flags = pack.pad[3] & 0xffff
    cell_meshes = []
    for first, count in cells:
        for k in range(first, first + count):
            assert not struct.unpack_from('<I', pack.instances[k], 96)[0] & 0x80000000, 'a cell instance is an object'
            cell_meshes.append(L.mesh_of(pack, k))
    assert len(set(cell_meshes)) == len(cell_meshes), 'a mesh in two cells'
    object_meshes = {L.mesh_of(pack, i) for i in range(len(pack.instances))
                     if struct.unpack_from('<I', pack.instances[i], 96)[0] & 0x80000000}
    assert not object_meshes & set(cell_meshes), 'a cell mesh is also an object mesh'
    stats = defaultdict(int)
    stats['pack_faces'] = len(pack.faces)
    stats['object_meshes'] = len(pack.meshes) - len(cell_meshes)
    stats['object_faces'] = sum(pack.meshes[m][3] for m in range(len(pack.meshes)) if m not in set(cell_meshes))
    out_cells = []
    live_meshes = []
    for m in sorted(cell_meshes):
        vf, vc, ff, fc = pack.meshes[m][:4]
        mode = pack.meshes[m][10]
        if not fc:
            continue
        live = sum(live_material(pack, flags, mode, L.face_material(pack.faces[f])) for f in range(ff, ff + fc))
        if live:
            live_meshes.append((m, fc, live))
            stats['live_meshes'] += 1
            stats['live_mesh_faces'] += fc
            stats['live_faces'] += live
            if not LIVE:
                stats['meshes_left'] += 1
                stats['faces_left'] += fc
                continue
        units, skew, drawn = mesh_units(pack, mats, m, flags)
        for k, v in skew.items():
            stats['skew' + k] += v
        stats['faces'] += drawn
        stats['units'] += len(units)
        stats['two_luma_units'] += sum(u['back'] for u in units)
        stats['unculled_units'] += sum(not u['cull'] for u in units)
        # level-of-detail groups of this mesh: face -> (group, level)
        lod_first, lod_count = pack.meshes[m][15] & 0xffff, pack.meshes[m][15] >> 16
        lod_of = {}
        if pack.lods:
            for g in range(lod_first, lod_first + lod_count):
                first = struct.unpack_from('<I', pack.lods[g], 0)[0]
                counts = struct.unpack_from('<3H', pack.lods[g], 4)
                at = first
                for level in range(3):
                    for f in range(at, at + counts[level]):
                        assert ff <= f < ff + fc
                        lod_of[f] = (g - lod_first, level)
                    at += counts[level]
        plain = defaultdict(list)
        lods = defaultdict(lambda: defaultdict(list))
        live_units = defaultdict(list)
        for u in units:
            if u['live']:
                assert u['face'] not in lod_of, 'a live face in a level-of-detail group'
                live_units[(u['face'], u['back'])].append(u)
            elif u['face'] in lod_of:
                g, level = lod_of[u['face']]
                lods[g][(level, u['header'])].append(u)
            else:
                plain[u['header']].append(u)
        spans = []
        for header in plain:
            for cluster in cut(plain[header], header[2] == 1):
                units_here = [u for part in cluster for u in part]
                group = [make_span(part, header, units_here, k > 0) for k, part in enumerate(cluster)]
                for k, s in enumerate(group):
                    s['order'] = (group[0]['centre'], k)
                spans.extend(group)
        # a live face's side: a span of its own (its header and colour are the frame's), no cone; the sides of one
        # header by position in clusters, as the other spans
        live_headers = defaultdict(list)
        for key in sorted(live_units):
            live_headers[live_units[key][0]['header']].append(key)
        for header, keys_here in live_headers.items():
            firsts = [live_units[key][0] for key in keys_here]
            for cluster in by_position(firsts):
                members = [key for key in keys_here if live_units[key][0] in cluster]
                units_here = [u for key in members for u in live_units[key]]
                group = []
                for k, key in enumerate(members):
                    s = make_span(live_units[key], header, units_here, k > 0)
                    s['cone'] = None
                    s['live'] = (key[0] - ff, int(key[1]))
                    group.append(s)
                for k, s in enumerate(group):
                    s['order'] = (group[0]['centre'], k)
                spans.extend(group)
        lod_records = []
        for g in sorted(lods):
            levels = [[], [], []]
            for (level, header), us in lods[g].items():
                levels[level].append(make_span(us, header))
            lod_records.append(dict(group=g, levels=levels))
        out_cells.append(dict(mesh=m, vertex_first=vf, spans=spans, lods=lod_records, faces=drawn))
    return pack, mats, out_cells, stats, live_meshes


def serialise(course, pack, mats, cells, want_faces):
    def align(buf):
        return buf + b'\0' * ((-len(buf)) % 32)
    keys = set()
    binding_of = {}
    for cell in cells:
        every = list(cell['spans']) + [s for lod in cell['lods'] for lv in lod['levels'] for s in lv]
        for s in every:
            keys.add(s['header'])
            binding_of.setdefault(s['header'], s['units'][0]['binding'])
    # one list after the other; inside a list a class's headers together (culled, unculled, layers)
    keys = sorted(keys, key=lambda h: (h[0], str(h[1]), h[2], h[3]))
    hid = {h: k for k, h in enumerate(keys)}
    assert len(keys) <= 65535
    stream = bytearray()
    faces_side = []  # per u16 of the stream: face+1 of the triangle the vertex there closes (0: none)
    span_table, lod_table, cell_table, cluster_table = bytearray(), bytearray(), bytearray(), bytearray()
    n_spans = n_lods = n_strips = n_vertices = 0
    mesh_cell = [0xffff] * len(pack.meshes)

    def quantise(s):
        """The span's cone as the file holds it: float32 apex, the axis in units of 1/32767 (the renderer reads it
        unnormalised and scales the cutoff by its length), the cutoff rounded up; checked against the triangles with
        those very numbers. None when it no longer holds."""
        axis, apex, cutoff = s['cone']
        q = np.round(np.array(axis) * 32767.0)
        qa = q / 32767.0
        tris = [x for u in s['units'] for x in unit_normals(u)]
        mindp = min(dot3(n, qa) for n, p in tris) / norm3(qa)
        if mindp < 0.05:
            return None
        a32 = np.array(apex, dtype=np.float32).astype(np.float64)
        # the apex stays behind every triangle's plane after rounding
        if any(dot3(n, p - a32) < 1e-5 * (1.0 + float(np.abs(p).max())) for n, p in tris):
            return None
        need = math.sqrt(max(0.0, 1.0 - mindp * mindp)) + 2e-3
        c = int(math.ceil(need * 32767.0))
        if c >= 32767:
            return None
        return tuple(float(x) for x in a32), tuple(int(x) for x in q), c

    def put_span(s, c, lod=False):
        nonlocal n_spans, n_strips, n_vertices
        offset = len(stream)
        for st in s['strips']:
            n = len(st['verts'])
            assert n >= 3
            stream.extend(struct.pack('<HHI', n, st['binding'], 0))
            faces_side.extend([0] * 4)
            # vertex k of a strip closes triangle k-2
            tags = [0, 0] + [f + 1 for f in st['faces']]
            if INDEXED:
                idx = list(st['index'])
                tg = list(tags)
                if len(idx) & 1:
                    idx.append(0)
                    tg.append(0)
                stream.extend(struct.pack(f'<{len(idx)}H', *idx))
                faces_side.extend(tg)
            else:
                for (xyz, uv), tag in zip(st['verts'], tags):
                    stream.extend(struct.pack('<3f2H', *xyz, uv[0], uv[1]))
                    faces_side.extend([tag] + [0] * 7)
            n_strips += 1
            n_vertices += n
        if not s['same'] and not lod:
            b = s['bounds']
            cluster_table.extend(struct.pack('<6f', f32_down(b[0]), f32_down(b[1]), f32_down(b[2]),
                                             f32_up(b[3]), f32_up(b[4]), f32_up(b[5])))
        cone = s['cone'] and quantise(s)
        live = s.get('live')
        if live:
            tail = struct.pack('<3I3hh', live[0], live[1], 0, 0, 0, 0, 0)
        elif cone:
            apex, axis, cutoff = cone
            tail = struct.pack('<3f3hh', *apex, *axis, cutoff)
        else:
            tail = struct.pack('<3f3hh', 0, 0, 0, 0, 0, 0, 0)
        assert s['vertices'] <= 65535 and len(s['strips']) <= 65535 and c < 1 << 13
        span_table.extend(tail + struct.pack('<IHHHH', offset, hid[s['header']], s['vertices'], len(s['strips']),
                                             (1 if cone else 0) | (2 if s['same'] else 0) | (4 if live else 0) | c << 3))
        n_spans += 1

    def ordered(spans):
        return sorted(spans, key=lambda s: (hid[s['header']], s.get('order', (s['centre'], 0))))
    for c, cell in enumerate(cells):
        mesh_cell[cell['mesh']] = c
        op = ordered([s for s in cell['spans'] if s['header'][0] == 0])
        pt = ordered([s for s in cell['spans'] if s['header'][0] == 1])
        first_span = n_spans
        first_cluster = len(cluster_table) // 24
        for part in (op, pt):
            if part:
                part[0]['same'] = False  # a list's first span carries its bounds
            for s in part:
                put_span(s, c)
        first_lod = n_lods
        total = sum(s['vertices'] for s in op + pt)
        for lod in cell['lods']:
            counts = []
            lod_first = n_spans
            worst = 0
            for level in range(3):
                lo = ordered([s for s in lod['levels'][level] if s['header'][0] == 0])
                lp = ordered([s for s in lod['levels'][level] if s['header'][0] == 1])
                assert len(lo) < 256 and len(lp) < 256
                counts += [len(lo), len(lp)]
                for s in lo + lp:
                    put_span(s, c, True)
                worst = max(worst, sum(s['vertices'] for s in lo + lp))
            total += worst
            lod_table.extend(struct.pack('<I6BHI', lod_first, *counts, lod['group'], 0))
            n_lods += 1
        assert len(op) <= 65535 and len(pt) <= 65535 and len(cell['lods']) <= 65535
        cell_table.extend(struct.pack('<IHHIHHIIII', first_span, len(op), len(pt), first_lod, len(cell['lods']), cell['mesh'],
                                      cell['vertex_first'], cell['faces'], total, first_cluster))
    header_table = bytearray()
    for h in keys:
        header_table.extend(struct.pack('<HBBBBH', binding_of[h], h[0], h[2], h[3], 0, 0))
    body = bytearray()
    for part in (struct.pack(f'<{len(mesh_cell)}H', *mesh_cell), cell_table, lod_table, header_table, cluster_table,
                 span_table, stream):
        body = align(body) if body else body
        body += part
    body = align(body)
    header = struct.pack('<16I', MAGIC, 64 + len(body), course, STAGE, 1 if INDEXED else 0, len(pack.meshes),
                         len(pack.faces), len(cells), len(keys), n_spans, n_lods, n_strips, n_vertices, len(stream),
                         len(pack.vertices), len(cluster_table) // 24)
    sizes = dict(mesh_map=2 * len(mesh_cell), cells=len(cell_table), lods=len(lod_table), headers=len(header_table),
                 clusters=len(cluster_table), spans=len(span_table), stream=len(stream))
    side = struct.pack(f'<{len(faces_side)}I', *faces_side) if want_faces else None
    return header + bytes(body), sizes, dict(headers=len(keys), spans=n_spans, lods=n_lods, strips=n_strips,
                                             vertices=n_vertices), side


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    course, assets, out = int(args[0]), args[1], args[2]
    pack, mats, cells, stats, live = build(course, assets)
    data, sizes, counts, side = serialise(course, pack, mats, cells, '--faces' in sys.argv)
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, NAME[course])
    if COLOUR:
        path += ' (not written: WORLD_SPANS_COLOUR measures only)'
    else:
        open(path, 'wb').write(data)
    if side is not None:
        open(os.path.join(out, f'c{course}-spans.dwf'), 'wb').write(side)
    spans = [s for c in cells for s in c['spans']]
    lod_spans = [s for c in cells for lod in c['lods'] for lv in lod['levels'] for s in lv]
    culled = [s for s in spans if s['header'][2] == 1]
    tris = sum(len(st['verts']) - 2 for s in spans + lod_spans for st in s['strips'])
    numbers = dict(course=course, file=len(data), sizes=sizes, counts=counts, stats=dict(stats), indexed=INDEXED,
                   faces_a_span=FACES, cone_degrees=CONE, cells=len(cells),
                   plain_spans=len(spans), lod_spans=len(lod_spans), culled_spans=len(culled),
                   culled_with_cone=sum(1 for s in culled if s['cone']),
                   vertices_a_triangle=round(counts['vertices'] / max(1, tris), 3),
                   vertices_a_face=round(counts['vertices'] / max(1, stats['units']), 3),
                   live_meshes=[dict(mesh=m, faces=fc, live=lv) for m, fc, lv in live])
    json.dump(numbers, open(os.path.join(out, f'c{course}-spans.json'), 'w'), indent=1)
    print(f'{L.NAMES[course]}: {path} {len(data)} bytes ({"indexed" if INDEXED else "linear"}); {len(cells)} cell meshes, '
          f'{stats["faces"]} faces as {stats["units"]} units ({stats["two_luma_units"]} backs of two-luma faces, '
          f'{stats["unculled_units"]} unculled), {counts["headers"]} headers, {len(spans)} spans '
          f'({len(culled)} culled, {numbers["culled_with_cone"]} with a cone) + {len(lod_spans)} of {counts["lods"]} '
          f'level-of-detail groups, {counts["strips"]} strips, {counts["vertices"]} vertices '
          f'({numbers["vertices_a_triangle"]} a triangle, {numbers["vertices_a_face"]} a unit)')
    print(f'  sizes {sizes}')
    print(f'  one-sided and two-luma faces by the angle between a triangle\'s plane and the supplied normal: '
          f'<1 deg {stats["skew<1"]}, <5 {stats["skew<5"]}, >=5 {stats["skew>=5"]}; quads drawn as two triangles '
          f'(their triangles wind against each other) {stats["skewfolded"]}; quads fanned from another corner '
          f'(a corner on an edge) {stats["skewrefanned"]}; fan triangles left out as lines {stats["skewslivers"]} '
          f'(faces left out whole {stats["skewfaces_without_area"]})')
    print(f'  on today\'s path: {stats["object_meshes"]} meshes that are no cell\'s with {stats["object_faces"]} faces, '
          f'and {stats["meshes_left"]} cell meshes with {stats["faces_left"]} faces; cell meshes with live specular '
          f'faces: {stats["live_meshes"]} with {stats["live_mesh_faces"]} faces ({stats["live_faces"]} live)')


if __name__ == '__main__':
    main()
