#!/usr/bin/env python3
"""Far direct (render only): the far blocks of tools/far_blocks.py as one precomputed file per course (DNFD), drawn
by a path of their own (include/far_direct.h, make NATIVE_FAR_DIRECT=1) instead of as world instances. The arcade
never draws these faces (they lie beyond its 5x5 cell window), so they need not be word-exact with anything: they
must look like today's far blocks, keep the textures, and leave everything gameplay reads alone (the far direct set
uses the unsplit world pack and scenery file; the DNFD file holds its own copy of the far faces).

Everything a face decision needs is taken offline, per section of road:
  - which faces: the faces of the blocks the section lists (full lists: the DNF given, with every block whose faces
    the section sees with THRESHOLD pixels or more, gaps up to GAP sections filled; tools/far_blocks.py's rule without
    the budget), less the faces no pose sees from a section listing their block (far_lod's drop), less one-sided faces
    whose back every pose of the section sees (by MARGIN world units at least);
  - the side: one-sided faces (and each side of a two-sided face with two lumas, its back as a face of its own with
    the winding reversed) are drawn under a header with PVR culling, so faces whose side changes inside a section
    need no test; two-sided faces with one luma under a header without culling;
  - level of detail (Beginner's trees): per section the level of the nearest pose's distance (no hysteresis);
  - order: per block the faces of one header (list, binding class, culling, depth layer) together, inside that by the
    sections that need them (sections list spans of a block, not single faces), in strips (one binding a strip, so
    one colour a strip); per section the spans sorted by header across its blocks: one header change per header.
The runtime (C) only picks the camera's section, tests each listed block (window cell, bounds against the view;
within the TA budget, the blocks in priority order) and writes the spans of the blocks it keeps.

DNFD (courseN-far.dfd, far.dfd for course 0), little-endian, tables 32-byte aligned:
  header (64 bytes): u32 magic 'DNFD', size, slot, sections, section_records, records, blocks, headers, spans,
    strips, vertices, block_entries, stage, flags (bit 0: indexed), stream bytes, span references
  f32 x, y, z of each route-0 record (records)
  sections: per section u32 block_first, u16 block_count, u16 op_spans, u32 first span reference, u16 pt_spans, u16 0
  block entries: u16 block, u16 TA vertices of its spans in this section (most far pixels a face first)
  blocks: f32 min x, y, z, max x, y, z (of the faces kept), u16 cell, u16 mesh, u32 vertex_first (32 bytes; the
    unsplit world pack's mesh of the block and its first vertex when indexed, else 0)
  headers: u16 binding (the material binding whose class the header is), u8 list (0 opaque, 1 punch-through),
    u8 culling (0 none, 1 cull the back), u8 depth layer, u8 0, u16 0
  spans (each distinct one once): u32 byte offset of the first strip in the stream, u16 block, u16 header,
    u16 strips, u16 TA vertices
  span references: per section its spans (u16 each: opaque ones, then punch-through ones), zero padding
  stream: per strip u16 vertices, u16 binding (its colour), u32 0 (the renderer writes the binding's ARGB), then per
    vertex f32 x, y, z, u16 u, u16 v (the vertex table's integers: the writer maps them with the header's class, as
    the game's corner writer does); indexed (FAR_DIRECT_INDEXED=1): per vertex u16, the block's mesh-local vertex of
    the unsplit world pack (whose vertices have that same 16-byte layout), padded to 4 bytes. A culled strip's even
    triangles are clockwise on the screen (y down) when they face the camera.

usage:
  far_direct.py COURSE ASSETS DNF SOURCE VIS OUT [--hold-out] [--compare pose ...] [--write-dnf]
    COURSE 0 Beginner, 1 Expert, 2 Advanced.  ASSETS: the far-lists pack set (split world pack and its DNV: the
    block partition).  DNF: the lists to start from (assets7's for Advanced).  SOURCE: the unsplit pack set (the far
    direct set's world pack, the .fvs numbering).  VIS: cC-rR.fvs of tools/far_visibility.c, one per opponent route (R 0..7).
    OUT: the DNFD file and cC.json (numbers); --write-dnf also the full lists as a DNF for the split set
    (OUT/<dnf name>); --hold-out: the face choice from 7 routes, what the 8th misses; --compare: far-only pixels of
    today's blocks and of the DNFD at poses route:record:view:yaw (PNG previews, build/nr/fd).
environment: FAR_DIRECT_MARGIN (world units, 2), FAR_DIRECT_GAP (TA vertices a span may draw in vain to join the next,
  4), FAR_DIRECT_THRESHOLD (4), FAR_DIRECT_FILL (4), FAR_DIRECT_FULL (1; 0: the DNF's lists as they are), FAR_DIRECT_INDEXED (0), FAR_DIRECT_SECTION_TA (0), FAR_DIRECT_STAGE (5: the material stage of build stage 6), FAR_DIRECT_MIN_PX (1), FAR_DIRECT_COLOUR (0; 1: strips across
  bindings, one colour a vertex: measured only, not written), POSES (build/pvs/poses-drv-cC.txt).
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

MARGIN = float(os.environ.get('FAR_DIRECT_MARGIN', 2.0))
GAP = int(os.environ.get('FAR_DIRECT_GAP', 4))
THRESHOLD = int(os.environ.get('FAR_DIRECT_THRESHOLD', 4))
FILL = int(os.environ.get('FAR_DIRECT_FILL', 4))
STAGE = int(os.environ.get('FAR_DIRECT_STAGE', 5))  # material stage: NM_SCENERY_MATERIAL_STAGE of build stage 6
MIN_PX = int(os.environ.get('FAR_DIRECT_MIN_PX', 1))  # a face is drawn when some pose of a listing section shows it with MIN_PX pixels
COLOUR = int(os.environ.get('FAR_DIRECT_COLOUR', 0))
INDEXED = int(os.environ.get('FAR_DIRECT_INDEXED', 0))  # 1: strips name the unsplit world pack's vertices (u16 each)
SECTION_TA = int(os.environ.get('FAR_DIRECT_SECTION_TA', 0))  # a section's TA vertices at most (blocks by priority; 0: all)
OBJECTS_PX = int(os.environ.get('FAR_DIRECT_OBJECTS_PX', 2))  # world objects: a cell's objects show this many pixels (0: no table)
DROP = int(os.environ.get('FAR_DIRECT_DROP', 0))  # 1: faces no pose of a listing section sees leave (far_lod's drop)
SEEN = int(os.environ.get('FAR_DIRECT_SEEN', -1))  # -1: seen from any section listing the block; k>=0: from s-k..s+k
FULL = int(os.environ.get('FAR_DIRECT_FULL', 1))  # 0: the DNF's lists as they are (with its section budget)
GROUP = os.environ.get('FAR_DIRECT_GROUP', 'sig')  # sig: by need signature; normal: by normal direction (26 bins); none
MAGIC = 0x44464e44  # 'DNFD'
NAMES = L.NAMES
FAR_NAME = ['far.dfd', 'course1-far.dfd', 'course2-far.dfd']
GUARD = 2048.0
NEAR = 1.0
CX, CY, FX, FY = 248.0, 176.0, 310.0, 320.0
# bench (build/nr/bench/RESULTS.md) and console (build/nr/PHASE4.md) costs, microseconds
US_TA = 0.16          # bus floor a TA vertex or header
US_DIRECT_ASM = 0.25  # linear 20-byte corner, FTRV + SQ in assembly (C20)
US_DIRECT_C = 0.33    # the same in C with SH4ZAM (C20c)
US_TODAY = 0.95       # the stream path's measured cost a TA vertex in the game (PHASE4: 4.31 ms / 4,490)
US_SPAN = 0.15        # a span's record, block state test and loop set-up (estimate, ~30 cycles)
SLIVER = 1e-4         # a triangle with less area than this times its longest edge squared is a line
US_BLOCK = 0.6        # a listed block's window and bounds test (estimate, ~120 cycles)


def dnf_name(course):
    return L.FAR[course] + '.dnf'


def read_fvs_one(path, faces):
    d = open(path, 'rb').read()
    magic, F, first, end = struct.unpack_from('<4I', d, 0)
    assert magic == 0x32535646 and F == faces, (path, F, faces)
    return first, end, np.frombuffer(d, np.uint8, F * (end - first), 16).reshape(end - first, F).T


def fill_gaps(sig, gap):
    S = len(sig)
    if gap and sig.any() and not sig.all():
        on = np.flatnonzero(sig)
        for a, b in zip(on, np.roll(on, -1)):
            g = (b - a - 1) % S
            if 0 < g <= gap:
                for k in range(1, g + 1):
                    sig[(a + k) % S] = True
    return sig


class Course:
    def __init__(self, course, assets, dnf, source, vis):
        self.course = course
        self.pack = Pack(open(os.path.join(assets, L.WORLD[course] + '.dnm'), 'rb').read())
        self.cells = L.read_cells(os.path.join(assets, L.SCENERY[course] + '.dnv'))
        self.points, self.section_records, self.dnf_lists = L.read_far(dnf)
        self.mats = L.Materials(os.path.join(assets, L.WORLD[course] + '.dnt'))
        self.S = len(self.dnf_lists)
        pack = self.pack
        self.inst_cell = {}
        for c, (first, count) in enumerate(self.cells):
            for k in range(first, first + count):
                self.inst_cell[k] = c
        self.cell_instances = sorted(self.inst_cell)
        src = Pack(open(os.path.join(source, L.WORLD[course] + '.dnm'), 'rb').read())
        self.src = src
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
        self.src_mesh_of = {}
        for sm in range(len(src.meshes)):
            vf_, vc_, ff_, fc_ = src.meshes[sm][:4]
            for f_ in range(ff_, ff_ + fc_):
                self.src_mesh_of[f_] = sm
        self.source_face = {}
        cell_meshes = sorted({L.mesh_of(pack, i) for i in self.cell_instances})
        for m in cell_meshes:
            for key, fs in keys(pack, [m]).items():
                got = src_keys[key]
                for j, f in enumerate(fs):
                    self.source_face[f] = got[min(j, len(got) - 1)]
        # per-route visibility: P[r] (source faces x sections), max over the route's poses
        self.route_pixels = []
        for r in range(8):
            out = np.zeros((self.src_faces, self.S), dtype=np.uint8)
            first, end, block = read_fvs_one(os.path.join(vis, f'c{course}-r{r}.fvs'), self.src_faces)
            out[:, first:end] = block
            self.route_pixels.append(out)
        # world objects (far_visibility.c FAR_OBJECTS_OUT): per section the cells whose objects show past the window,
        # gaps up to FILL sections filled and one section either side added (no flicker at a section's edge)
        self.object_cells = None
        if OBJECTS_PX and os.path.exists(os.path.join(vis, f'c{course}-r0.fvo')):
            M = np.zeros((self.S, 256), dtype=np.uint8)
            for r in range(8):
                d = np.fromfile(os.path.join(vis, f'c{course}-r{r}.fvo'), np.uint8)
                M = np.maximum(M, d[12:].reshape(self.S, 256))
            seen = M >= OBJECTS_PX
            for c in range(256):
                if seen[:, c].any():
                    col = fill_gaps(seen[:, c].copy(), FILL)
                    seen[:, c] = col | np.roll(col, 1) | np.roll(col, -1)
            self.object_cells = seen
        # level-of-detail groups of the split pack: face -> (group, level); level-0 faces' group
        self.lod_of = {}
        self.lod_groups = []
        for g, lod in enumerate(pack.lods):
            first = struct.unpack_from('<I', lod, 0)[0]
            counts = struct.unpack_from('<3H', lod, 4)
            levels = lod[10]
            centre = struct.unpack_from('<3f', lod, 12)
            depth = struct.unpack_from('<2f', lod, 24)
            at = first
            for level in range(3):
                for f in range(at, at + counts[level]):
                    self.lod_of[f] = (g, level)
                at += counts[level]
            self.lod_groups.append(dict(first=first, counts=counts, levels=levels, centre=np.array(centre),
                                        depth=[depth[k] if k + 1 < levels else math.inf for k in range(2)]))
        # poses: eyes per section (by the camera's nearest route record, as nm_far_section) and route
        poses = os.environ.get('POSES', f'build/pvs/poses-drv-c{course}.txt')
        self.poses = []
        for line in open(poses):
            v, window = L.view_of(line)
            t = line.split()
            self.poses.append(dict(route=int(t[3]), rec=int(t[5]), vw=int(t[7]), yaw=int(t[9]), view=v, window=window,
                                   eye=L.eye_of(v), section=self.section_of(L.eye_of(v)), line=line))

    def section_of(self, eye):
        return int(np.argmin(((self.points - eye) ** 2).sum(1))) // self.section_records

    def pixels(self, exclude=None):
        P = None
        for r in range(8):
            if r == exclude:
                continue
            P = self.route_pixels[r].copy() if P is None else np.maximum(P, self.route_pixels[r])
        return P

    def eyes(self, exclude=None):
        out = [[] for _ in range(self.S)]
        for p in self.poses:
            if p['route'] != exclude:
                out[p['section']].append(p['eye'])
        return [np.array(e).reshape(-1, 3) for e in out]

    def full_lists(self, P):
        """Per cell instance: the sections that list it (the DNF's lists, with every section where its faces show
        THRESHOLD pixels, gaps up to FILL filled: far_blocks.py without the budget)."""
        listed = {}
        in_dnf = defaultdict(set)
        for s, l in enumerate(self.dnf_lists):
            for i in l:
                in_dnf[i].add(s)
        for i in self.cell_instances:
            m = L.mesh_of(self.pack, i)
            vf, vc, ff, fc = self.pack.meshes[m][:4]
            if not fc:
                continue
            src = [self.source_face[f] for f in range(ff, ff + fc)]
            sig = fill_gaps((P[src] >= THRESHOLD).any(0), FILL) if FULL else np.zeros(self.S, dtype=bool)
            for s in in_dnf.get(i, ()):
                sig[s] = True
            if sig.any():
                listed[i] = sig
        return listed

    def corners(self, f, m):
        return L.Course.corners(self, f, m)


# ---------------------------------------------------------------------------------------------- the build
def class_key(mats, b):
    h0, h1, h2, h3, luma, resource, color = mats.bind[b]
    return (h0, h1, h2, h3, resource, None if resource == 65535 else color, mats.pidx[b])


def screen_sign(C):
    """kappa: the sign of a front face's screen area (y down) against sign(g . n), g its emission-order normal, from
    the first pose (a constant of the view transform's handedness)."""
    v = C.poses[0]['view']
    R = np.array([[v[0], v[3], v[6]], [v[1], v[4], v[7]], [v[2], v[5], v[8]]])
    return 1.0 if np.linalg.det(R) < 0 else -1.0


def build(C, P, eyes, listed):
    """The units drawn, their needs per section and the stream. Returns a dict with everything serialise() and the
    numbers need."""
    pack, mats, S = C.pack, C.mats, C.S
    kappa = C.kappa
    blocks = []      # per block: instance, mesh, cell, sections (bool S), units
    units = []       # dict(block, face, back, binding, header key, corners [(xyz, uv)], need bool S, tris)
    stats = defaultdict(int)
    for i in sorted(listed):
        sig = listed[i]
        m = L.mesh_of(pack, i)
        vf, vc, ff, fc = pack.meshes[m][:4]
        secs = np.flatnonzero(sig)
        b = len(blocks)
        blocks.append(dict(instance=i, mesh=m, cell=C.inst_cell[i], sections=sig, units=[], index={},
                           src_mesh=C.src_mesh_of[C.source_face[ff]] if fc else 0))
        # level of detail per (group, section): the level of the nearest eye of the section
        lod_level = {}
        for f in range(ff, ff + fc):
            if f in C.lod_of:
                g = C.lod_of[f][0]
                if g in lod_level:
                    continue
                grp = C.lod_groups[g]
                lv = np.zeros(S, dtype=np.int8)
                for s in secs:
                    e = eyes[s]
                    if not len(e):
                        continue
                    d = float(np.sqrt(((e - grp['centre']) ** 2).sum(1)).min()) * 280.0 / FY
                    level = 0
                    while level < 2 and d > grp['depth'][level]:
                        level += 1
                    lv[s] = level
                lod_level[g] = lv
        for f in range(ff, ff + fc):
            face = pack.faces[f]
            stats['block_faces'] += 1
            mat = L.face_material(face)
            hdr = L.material_header(pack, mat)
            attribute = L.face_attribute(face)
            if L.material_stage(pack, mat) > STAGE or not attribute & 0x300 or hdr[0] & 0x8000:
                stats['not_drawn'] += 1
                continue
            src = C.source_face[f]
            if f in C.lod_of:
                g, level = C.lod_of[f]
                grp = C.lod_groups[g]
                lvl = lod_level[g]
                at_level = (lvl == level)
                # seen: the group's level-0 faces
                g0 = [C.source_face[x] for x in range(grp['first'], grp['first'] + grp['counts'][0])]
                seen_s = (P[g0] > 0).any(0) if g0 else np.zeros(S, dtype=bool)
            else:
                at_level = np.ones(S, dtype=bool)
                seen_s = P[src] > 0
            if MIN_PX > 1:
                if f in C.lod_of:
                    seen_s = (P[g0] >= MIN_PX).any(0) if g0 else np.zeros(S, dtype=bool)
                else:
                    seen_s = P[src] >= MIN_PX
            seen = bool(seen_s[secs].any()) or not DROP
            if SEEN >= 0:
                near = seen_s.copy()
                for k in range(1, SEEN + 1):
                    near |= np.roll(seen_s, k) | np.roll(seen_s, -k)
                at_level = at_level & near
            if not seen:
                stats['never_seen'] += 1
                continue
            two = bool(attribute & (1 << 17))
            front = L.face_binding(pack, mats, f)
            back = L.face_binding(pack, mats, f, back=True) if two else None
            xyz, uv = C.corners(f, m)
            xyz = np.array(xyz, dtype=np.float64)
            n = np.array(L.face_normal(face), dtype=np.float64)
            ln = np.linalg.norm(n)
            n = n / ln if ln > 0 else n
            # side per section
            d_min = np.full(S, -np.inf)
            d_max = np.full(S, np.inf)
            for s in secs:
                e = eyes[s]
                if len(e):
                    d = (xyz[2] - e) @ n
                    d_min[s], d_max[s] = d.min(), d.max()
            all_back = d_max < -MARGIN
            all_front = d_min > MARGIN
            cut = ((hdr[0] >> 13) & 3) == 3
            layer = face[30]
            # orientation: front-facing emission order clockwise on screen (y down)
            # A quad with a fan triangle whose corners lie in a line (a corner on an edge) is fanned from the corner
            # that gives two real triangles (world_spans.py's rule): the first triangle of the fan winds the face,
            # and a line has no side.
            n_c = face_count(face)
            order = list(range(n_c))

            def fan_of(q):
                out = []
                for t in range(1, n_c - 1):
                    gt = np.cross(q[t] - q[0], q[t + 1] - q[0])
                    longest = max(float(np.linalg.norm(q[t] - q[0])), float(np.linalg.norm(q[t + 1] - q[0])),
                                  float(np.linalg.norm(q[t + 1] - q[t])))
                    if float(np.linalg.norm(gt)) / 2 >= SLIVER * longest * longest:
                        out.append(kappa * float(gt @ n) > 0)
                return out
            fan = fan_of(xyz)
            if n_c == 4 and len(fan) < 2:
                for turn in (1, 2, 3):
                    rotated = [(k + turn) % 4 for k in range(4)]
                    other = fan_of(xyz[rotated])
                    if len(other) == 2 and other[0] == other[1]:
                        order, fan = rotated, other
                        stats['refanned'] += 1
                        break
            if fan:
                front_cw = fan[0]
            else:
                g = np.cross(xyz[1] - xyz[0], xyz[2] - xyz[0])
                front_cw = kappa * float(g @ n) > 0
            if not front_cw:
                order = [order[0]] + order[1:][::-1]
            corners = [(tuple(xyz[k]), tuple(uv[k])) for k in order]
            # the unsplit pack's vertex of each corner (mesh-local): the indexed stream names them
            sface = C.src.faces[src]
            assert C.src_mesh_of[src] == blocks[b]['src_mesh'], 'a block spans two source meshes'
            sidx = face_indices(sface)[:face_count(sface)]
            for k in range(face_count(face)):
                blocks[b]["index"].setdefault((tuple(xyz[k]), tuple(uv[k])), sidx[k])
            base = dict(block=b, face=f, src=src, list=int(cut), layer=layer)
            if not two:
                need = sig & ~all_back & at_level
                units.append(dict(base, back=False, binding=front, cull=1, corners=corners, need=need))
                stats['one_sided'] += 1
                stats['all_back_pairs'] += int((sig & all_back & at_level).sum())
            elif back == front:
                units.append(dict(base, back=False, binding=front, cull=0, corners=corners, need=sig & at_level))
                stats['two_sided_one_luma'] += 1
            else:
                units.append(dict(base, back=False, binding=front, cull=1, corners=corners,
                                  need=sig & ~all_back & at_level))
                units.append(dict(base, back=True, binding=back, cull=1, corners=[corners[0]] + corners[1:][::-1],
                                  need=sig & ~all_front & at_level))
                stats['two_lumas'] += 1
            blocks[b]['units'].extend(range(len(units) - (2 if two and back != front else 1), len(units)))
    # units no section needs (every listing section sees their back, or another level of detail) are not written
    keep = [k for k, u in enumerate(units) if u['need'].any()]
    stats['units_never_needed'] = len(units) - len(keep)
    renumber = {k: n for n, k in enumerate(keep)}
    units = [units[k] for k in keep]
    for blk in blocks:
        blk['units'] = [renumber[k] for k in blk['units'] if k in renumber]
    for u in units:
        if u['binding'] is None:
            raise SystemExit(f'face {u["face"]}: no binding')
        u['header'] = (u['list'], class_key(mats, u['binding']), u['cull'], u['layer'])
    return blocks, units, stats


def stripify_group(units_here, oriented):
    """Strips of a set of units (one header, one need signature and, unless COLOUR, one binding): triangles of
    every unit over welded corners (position and u, v), far_lod's greedy strips."""
    ids = {}
    tris, owner = [], []
    for k, u in enumerate(units_here):
        vid = []
        for c in u['corners']:
            vid.append(ids.setdefault(c, len(ids)))
        for t in range(1, len(vid) - 1):
            tris.append((vid[0], vid[t], vid[t + 1]))
            owner.append(k)
    rev = {v: c for c, v in ids.items()}
    out = []
    for seq, order in L.stripify(tris, oriented=oriented):
        out.append(([rev[v] for v in seq], [owner[t] for t in order]))
    return out


def group_key(u):
    if GROUP == 'sig':
        return u['need'].tobytes()
    if GROUP == 'normal':
        c = np.array([x[0] for x in u['corners']])
        g = np.cross(c[1] - c[0], c[2] - c[0])
        ln = np.linalg.norm(g)
        if ln <= 0:
            return (0, 0, 0)
        g = g / ln
        return tuple(int(np.sign(x)) if abs(x) > 0.38 else 0 for x in g)
    return 0


def order_signatures(sigs):
    """Greedy order of need signatures (bool arrays) so that a section's needed ones run together."""
    left = list(range(len(sigs)))
    if not left:
        return []
    cur = max(left, key=lambda k: sigs[k].sum())
    out = [cur]
    left.remove(cur)
    while left:
        cur = min(left, key=lambda k: (int((sigs[k] ^ sigs[out[-1]]).sum()), -int(sigs[k].sum())))
        out.append(cur)
        left.remove(cur)
    return out


def layout(C, blocks, units, P):
    """Headers, per block the strips (grouped by header, by need, by binding) and per section the spans."""
    S = C.S
    mats = C.mats
    keys = sorted({u['header'] for u in units}, key=lambda h: (h[0], str(h[1]), h[2], h[3]))
    header_index = {h: k for k, h in enumerate(keys)}
    header_binding = {}
    for u in units:
        header_binding.setdefault(u['header'], u['binding'])
    strips = []      # dict(block, header, binding, verts [(xyz, uv)], need, units)
    for b, blk in enumerate(blocks):
        by_header = defaultdict(list)
        for k in blk['units']:
            by_header[header_index[units[k]['header']]].append(k)
        blk['strip_first'] = len(strips)
        blk['header_ranges'] = []
        for h in sorted(by_header):
            first = len(strips)
            by_sig = defaultdict(list)
            for k in by_header[h]:
                by_sig[group_key(units[k])].append(k)
            made = []
            for gk in by_sig:
                group = by_sig[gk]
                parts = defaultdict(list)
                for k in group:
                    parts[None if COLOUR else units[k]['binding']].append(k)
                for part in sorted(parts, key=lambda x: -1 if x is None else x):
                    here = [units[k] for k in parts[part]]
                    oriented = keys[h][2] == 1
                    for verts, owners in stripify_group(here, oriented):
                        need = np.zeros(S, dtype=bool)
                        for o in owners:
                            need |= here[o]['need']
                        made.append(dict(block=b, header=h, binding=here[owners[0]]['binding'], verts=verts,
                                         need=need, units=[parts[part][o] for o in owners],
                                         colours=[here[o]['binding'] for o in owners]))
            # strips with equal needs together, needs in an order that keeps a section's strips together
            by_need = defaultdict(list)
            for st in made:
                by_need[st['need'].tobytes()].append(st)
            need_keys = list(by_need)
            for j in order_signatures([np.frombuffer(x, dtype=bool) for x in need_keys]):
                strips.extend(by_need[need_keys[j]])
            blk['header_ranges'].append((h, first, len(strips)))
        blk['strip_end'] = len(strips)
    # per section: its blocks (priority: far pixels a face) and spans
    sections = []
    for s in range(S):
        listed_blocks = [b for b, blk in enumerate(blocks) if blk['sections'][s]]
        value = {}
        for b in listed_blocks:
            src = [units[k]['src'] for k in blocks[b]['units']]
            value[b] = float(P[src, s].astype(np.int64).sum()) / max(1, len(src))
        listed_blocks.sort(key=lambda b: -value[b])
        spans = []
        block_vertices = defaultdict(int)
        for b in listed_blocks:
            for h, first, end in blocks[b]['header_ranges']:
                k = first
                while k < end:
                    if not strips[k]['need'][s]:
                        k += 1
                        continue
                    a = k
                    last = k
                    k += 1
                    while k < end:
                        if strips[k]['need'][s]:
                            last = k
                            k += 1
                            continue
                        # gap: draw it in vain when it is short and needed strips follow
                        j, gap_v = k, 0
                        while j < end and not strips[j]['need'][s]:
                            gap_v += len(strips[j]['verts'])
                            j += 1
                        if j < end and gap_v <= GAP:
                            last = j
                            k = j + 1
                            continue
                        break
                    nv = sum(len(strips[x]['verts']) for x in range(a, last + 1))
                    spans.append((b, h, a, last + 1, nv))
                    block_vertices[b] += nv
                    k = last + 1
        if SECTION_TA:  # an offline budget: the blocks in priority order while the section's vertices fit
            kept, used = set(), 0
            for b in listed_blocks:
                if block_vertices[b] and used + block_vertices[b] <= SECTION_TA:
                    kept.add(b)
                    used += block_vertices[b]
            spans = [sp for sp in spans if sp[0] in kept]
            listed_blocks = [b for b in listed_blocks if b in kept]
        # global order: list, header, then the blocks' priority
        rank = {b: r for r, b in enumerate(listed_blocks)}
        spans.sort(key=lambda sp: (keys[sp[1]][0], sp[1], rank[sp[0]]))
        sections.append(dict(blocks=[(b, block_vertices[b]) for b in listed_blocks if block_vertices[b]], spans=spans))
    return keys, header_binding, strips, sections


def bounds_of(blocks, units):
    for blk in blocks:
        pts = np.array([c[0] for k in blk['units'] for c in units[k]['corners']]).reshape(-1, 3)
        blk['bounds'] = np.concatenate([pts.min(0), pts.max(0)]) if len(pts) else np.zeros(6)


def serialise(C, blocks, units, keys, header_binding, strips, sections):
    def align(buf):
        return buf + b'\0' * ((-len(buf)) % 32)
    # stream and strip offsets
    stream = bytearray()
    offsets = []
    for st in strips:
        offsets.append(len(stream))
        stream += struct.pack('<HHI', len(st['verts']), st['binding'], 0)
        if INDEXED:
            idx = [blocks[st['block']]['index'][c] for c in st['verts']]
            if len(idx) & 1:
                idx.append(0)
            stream += struct.pack(f'<{len(idx)}H', *idx)
        else:
            for xyz, uv in st['verts']:
                stream += struct.pack('<3f2H', *xyz, uv[0], uv[1])
    section_table, block_entries, span_table, span_refs = bytearray(), bytearray(), bytearray(), bytearray()
    n_entries = n_refs = 0
    distinct = {}
    for sec in sections:
        op = [sp for sp in sec['spans'] if keys[sp[1]][0] == 0]
        pt = [sp for sp in sec['spans'] if keys[sp[1]][0] == 1]
        section_table += struct.pack('<IHHIHH', n_entries, len(sec['blocks']), len(op), n_refs, len(pt), 0)
        for b, nv in sec['blocks']:
            block_entries += struct.pack('<HH', b, min(nv, 65535))
        n_entries += len(sec['blocks'])
        for b, h, a, e, nv in op + pt:
            k = distinct.get((b, h, a, e))
            if k is None:
                k = distinct[(b, h, a, e)] = len(distinct)
                span_table += struct.pack('<IHHHH', offsets[a], b, h, e - a, nv)
            span_refs += struct.pack('<H', k)
        n_refs += len(op) + len(pt)
    assert len(distinct) <= 65535
    block_table = bytearray()
    for blk in blocks:
        vf = C.src.meshes[blk['src_mesh']][0] if INDEXED else 0
        block_table += struct.pack('<6fHHI', *blk['bounds'], blk['cell'], blk['src_mesh'] if INDEXED else 0, vf)
    header_table = bytearray()
    for h in keys:
        header_table += struct.pack('<HBBBBH', header_binding[h], h[0], h[2], h[3], 0, 0)
    body = bytearray()
    for part in (struct.pack(f'<{3 * len(C.points)}f', *C.points.reshape(-1)), section_table, block_entries,
                 block_table, header_table, span_table, span_refs, stream):
        body = align(body) if body else body
        body += part
    body = align(body)
    flags = 1 if INDEXED else 0
    if C.object_cells is not None:  # NM_FD_OBJECTS: per section a bit a cell
        flags |= 2
        for s in range(C.S):
            words = [0] * 8
            for c in np.flatnonzero(C.object_cells[s]):
                words[c >> 5] |= 1 << (c & 31)
            body += struct.pack('<8I', *words)
    vertices = sum(len(st['verts']) for st in strips)
    header = struct.pack('<16I', MAGIC, 64 + len(body), C.course, C.S, C.section_records, len(C.points), len(blocks),
                         len(keys), len(distinct), len(strips), vertices, n_entries, STAGE, flags, len(stream),
                         n_refs)
    return header + bytes(body), dict(points=12 * len(C.points), sections=len(section_table),
                                      block_entries=len(block_entries), blocks=len(block_table),
                                      headers=len(header_table), spans=len(span_table), span_refs=len(span_refs),
                                      stream=len(stream))


# ---------------------------------------------------------------------------------------------- numbers
def view_points(v, pts):
    return L.to_view(v, pts)


def block_class(v, bounds):
    """0 outside the view, 1 crosses the near plane or the guard band (the clip path), 2 inside (direct)."""
    if not L.in_frustum(v, bounds):
        return 0
    b = bounds
    corners = np.array([[b[3] if c & 1 else b[0], b[4] if c & 2 else b[1], b[5] if c & 4 else b[2]] for c in range(8)])
    q = L.to_view(v, corners)
    z = q[:, 2]
    if (z < NEAR).any():
        return 1
    sx = q[:, 0] * FX / z
    sy = q[:, 1] * FY / z
    if (np.abs(sx) > GUARD).any() or (np.abs(sy) > GUARD).any():
        return 1
    return 2


def pose_direct(C, blocks, keys, strips, sections, pose, budget=0):
    """TA vertices, header changes, spans, blocks drawn / clipped of the far direct path at a pose."""
    v, window = pose['view'], pose['window']
    sec = sections[pose['section']]
    state = {}
    used = 0
    for b, nv in sec['blocks']:
        if window[blocks[b]['cell']]:
            state[b] = 0
            continue
        cls = block_class(v, blocks[b]['bounds'])
        if cls and budget and used + nv > budget:
            cls = 0
        state[b] = cls
        if cls:
            used += nv
    verts = heads = spans = 0
    prev = None
    for b, h, a, e, nv in sec['spans']:
        if not state[b]:
            continue
        spans += 1
        if h != prev:
            heads += 1
            prev = h
        verts += nv
    return dict(vertices=verts, headers=heads, spans=spans, blocks=sum(1 for x in state.values() if x),
                clipped=sum(1 for x in state.values() if x == 1), listed=len(sec['blocks']))


class Today:
    """Today's far blocks (world instances on the stream path), as far_lod counts them: per pose the faces that face
    the camera or are two-sided (strip vertices shared out), header runs of the drawn faces."""

    def __init__(self, C, lists):
        self.C = C
        self.lists = lists
        pack = C.pack
        self.pre = {}
        level0 = np.ones(len(pack.faces), dtype=bool)
        for lod in pack.lods:
            first = struct.unpack_from('<I', lod, 0)[0]
            counts = struct.unpack_from('<3H', lod, 4)
            level0[first + counts[0]:first + sum(counts)] = False
        C.level0 = level0
        for i in {i for l in lists for i in l}:
            m = L.mesh_of(pack, i)
            if m in self.pre:
                continue
            L.Course.full_cost(C, m)
            vf, vc, ff, fc = pack.meshes[m][:4]
            fs = [f for f in range(ff, ff + fc) if level0[f]]
            corner = np.array([C.corners(f, m)[0][2] for f in fs]).reshape(-1, 3)
            normal = np.array([L.face_normal(pack.faces[f]) for f in fs]).reshape(-1, 3)
            two = np.array([bool(L.face_attribute(pack.faces[f]) & (1 << 17)) for f in fs])
            cost = np.array([C.face_cost[f] for f in fs])
            key = [(L.face_material(pack.faces[f]), pack.faces[f][30]) for f in fs]
            self.pre[m] = (corner, normal, two, cost, key, np.array(pack.meshes[m][4:10]))

    def pose(self, pose):
        C = self.C
        v, window, eye = pose['view'], pose['window'], pose['eye']
        verts = heads = blocks = faces = 0
        for i in self.lists[pose['section']]:
            if window[C.inst_cell[i]]:
                continue
            corner, normal, two, cost, key, bounds = self.pre[L.mesh_of(C.pack, i)]
            if not L.in_frustum(v, bounds):
                continue
            blocks += 1
            front = ((corner - eye) * normal).sum(1) >= 0
            drawn = front | two
            verts += cost[drawn].sum()
            faces += int(drawn.sum())
            last = None
            for k in np.flatnonzero(drawn):
                if key[k] != last:
                    heads += 1
                    last = key[k]
        return dict(vertices=float(verts), headers=heads, blocks=blocks, faces=faces, rejected=0)


def summary(x):
    x = np.asarray(x, dtype=np.float64)
    return dict(mean=float(x.mean()), p95=float(np.percentile(x, 95)), max=float(x.max()))


def holdout(C, h, listed_all):
    """Face choice from the 7 routes other than h (visibility, lists and eyes); what route h's poses would miss: the
    pixel mass (far_visibility, per section the most a pose shows) of faces of listed blocks that the choice does not
    draw in a section although some route-h pose of the section sees their front (far_visibility rasters both sides,
    so a face whose back every route-h pose sees is not counted: the game culls it). h None: the choice from all 8
    routes, checked against each route's own poses (in-sample)."""
    P7 = C.pixels(exclude=h)
    E7 = C.eyes(exclude=h)
    listed7 = C.full_lists(P7)
    blocks, units, stats = build(C, P7, E7, listed7)
    drawn = defaultdict(lambda: np.zeros(C.S, dtype=bool))
    for u in units:
        drawn[u['face']] |= u['need']
    routes = range(8) if h is None else [h]
    out = dict(route=h, total=0, missed=0, missed_pairs=0, worst=0, list_missed=0, back_only=0)
    for r in routes:
        Ph = C.route_pixels[r].astype(np.int64)
        Eh = [[] for _ in range(C.S)]
        for p in C.poses:
            if p['route'] == r:
                Eh[p['section']].append(p['eye'])
        Eh = [np.array(e).reshape(-1, 3) for e in Eh]
        for i, sig in listed_all.items():
            m = L.mesh_of(C.pack, i)
            vf, vc, ff, fc = C.pack.meshes[m][:4]
            sig7 = listed7.get(i, np.zeros(C.S, dtype=bool))
            for f in range(ff, ff + fc):
                if f in C.lod_of:
                    continue
                face = C.pack.faces[f]
                src = C.source_face[f]
                px = Ph[src] * sig
                if not px.any():
                    continue
                out['total'] += int(px.sum())
                out['list_missed'] += int((px * ~sig7).sum())
                gone = np.flatnonzero((px > 0) & sig7 & ~drawn[f])
                if not len(gone):
                    continue
                two = bool(L.face_attribute(face) & (1 << 17))
                xyz, uv = C.corners(f, m)
                n = np.array(L.face_normal(face))
                for s_ in gone:
                    e = Eh[s_]
                    front = two or not len(e) or bool((((np.array(xyz[2]) - e) @ n) >= 0).any())
                    if front:
                        out['missed'] += int(px[s_])
                        out['missed_pairs'] += 1
                        out['worst'] = max(out['worst'], int(px[s_]))
                    else:
                        out['back_only'] += int(px[s_])
    return out


# ---------------------------------------------------------------------------------------------- pixels
def draw_direct(C, R, v, blocks, keys, strips, sections, pose, window):
    """The DNFD at a pose as the PVR would draw it: per span's strips, culling by screen winding (strip parity)."""
    sec = sections[pose['section']]
    state = {}
    for b, nv in sec['blocks']:
        state[b] = 0 if window[blocks[b]['cell']] else block_class(v, blocks[b]['bounds'])
    for b, h, a, e, nv in sec['spans']:
        if not state[b]:
            continue
        cull = keys[h][2]
        bias = 1.0 + keys[h][3] / 1024.0
        for x in range(a, e):
            st = strips[x]
            b0 = st['binding']
            img = C.mats.image(b0, keys[h][0] == 1)
            P = np.array([c[0] for c in st['verts']])
            UV = np.array([c[1] for c in st['verts']], dtype=np.float64)
            Pv = L.to_view(v, P)
            for k in range(len(st['verts']) - 2):
                a3 = [k, k + 1, k + 2] if k % 2 == 0 else [k + 1, k, k + 2]
                tri = Pv[a3]
                if cull:
                    z = tri[:, 2]
                    if (z > 0).all():
                        sx = CX + tri[:, 0] * FX / z
                        sy = CY - tri[:, 1] * FY / z
                        area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0])
                        if area < 0:
                            continue
                bk = st['colours'][k] if COLOUR else b0
                if img is None:
                    R.tri(tri, colour=C.mats.solid(bk), bias=bias)
                else:
                    image, (ox, oy) = img
                    U = np.stack([UV[a3, 0] / 8.0 - ox, UV[a3, 1] / 8.0 - oy], -1)
                    R.tri(tri, uv=U, image=image, bias=bias)


def draw_today(C, R, v, lists, pose, window, level_rule=True):
    """Today's far blocks of the pose's section (far_lod.draw_textured: the game's side test per face); level of
    detail by the runtime's rule (the view depth of the group's centre, no hysteresis) when level_rule."""
    for i in lists[pose['section']]:
        if window[C.inst_cell[i]]:
            continue
        m = L.mesh_of(C.pack, i)
        if not L.in_frustum(v, C.pack.meshes[m][4:10]):
            continue
        vf, vc, ff, fc = C.pack.meshes[m][:4]
        faces = []
        for f in range(ff, ff + fc):
            if f in C.lod_of and level_rule:
                g, level = C.lod_of[f]
                grp = C.lod_groups[g]
                z = float(L.to_view(v, grp['centre'][None])[0, 2]) * 280.0 / FY
                lv = 0
                while lv < 2 and z > grp['depth'][lv]:
                    lv += 1
                if lv != level:
                    continue
            elif not C.level0[f]:
                continue
            mat = L.face_material(C.pack.faces[f])
            if L.material_stage(C.pack, mat) > STAGE:
                continue
            faces.append(f)
        saved = C.level0
        C.level0 = np.ones(len(C.pack.faces), dtype=bool)
        L.draw_textured(C, R, v, m, faces)
        C.level0 = saved


def read_host(path):
    """tests/far_direct_host.c's dump: pose index -> (section, vertices, headers, records)."""
    out = {}
    d = open(path, 'rb').read()
    at = 0
    while at < len(d):
        magic, index, section, verts, heads, n = struct.unpack_from('<6I', d, at)
        assert magic == 0x45534f50
        out[index] = (section, verts, heads, np.frombuffer(d, np.uint32, n, at + 24))
        at += 24 + 4 * n
    return out


def draw_host(C, R, keys, words):
    """The TA words the C writers wrote (colour = binding, u, v = the vertex table's integers, z = q times the
    layer bias), as the PVR draws them: strips, culling by screen winding where the header culls."""
    k = 0
    cull = 0
    strip = []
    fx, fy = 640.0 / 496.0, 480.0 / 384.0
    n = len(words)
    while k < n:
        if words[k] == 0xffffffff:
            h, lst, cull = int(words[k + 1]), int(words[k + 2]), int(words[k + 3])
            bias = 1.0 + keys[h][3] / 1024.0
            k += 4
            continue
        w = words[k:k + 8]
        x, y, z, u, v = np.frombuffer(w[1:6].tobytes(), np.float32).astype(np.float64)
        strip.append((x / fx, y / fy, z / bias, u, v, int(w[6])))
        k += 8
        if w[0] == 0xf0000000:
            b0 = strip[-1][5]
            img = C.mats.image(b0, lst == 1)
            for t in range(len(strip) - 2):
                a3 = [t, t + 1, t + 2] if t % 2 == 0 else [t + 1, t, t + 2]
                pts = [strip[i] for i in a3]
                sx = np.array([p[0] for p in pts]); sy = np.array([p[1] for p in pts])
                if cull:
                    area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0])
                    if area < 0:
                        continue
                Z = np.array([1.0 / p[2] for p in pts])
                view_pts = np.stack([(sx - CX) * Z / FX, (CY - sy) * Z / FY, Z], -1)
                if img is None:
                    R.tri(view_pts, colour=C.mats.solid(b0), bias=bias)
                else:
                    image, (ox, oy) = img
                    U = np.array([[p[3] / 8.0 - ox, p[4] / 8.0 - oy] for p in pts])
                    R.tri(view_pts, uv=U, image=image, bias=bias)
            strip = []


CONTEXT = int(os.environ.get('FAR_DIRECT_CONTEXT', 0))  # 1: the comparisons also draw the window's cells (both alike)


def draw_window(C, R, v, window):
    for c in np.flatnonzero(window):
        first, count = C.cells[c]
        for k in range(first, first + count):
            m = L.mesh_of(C.pack, k)
            if L.in_frustum(v, C.pack.meshes[m][4:10]):
                L.draw_textured(C, R, v, m)


def compare(C, today_lists, blocks, keys, strips, sections, pose, out_dir, host=None):
    from PIL import Image, ImageDraw
    v, window = pose['view'], pose['window']
    Rt, Rd = L.Raster(), L.Raster()
    base = np.tile(L.SKY_RGB, (L.H, L.W, 1))
    if CONTEXT:  # the window's cells first, the same in both: far pixels are those the far geometry changes
        draw_window(C, Rt, v, window)
        Rt0, z0 = Rt.rgb.copy(), Rt.z.copy()
        Rd.rgb, Rd.z = Rt0.copy(), z0.copy()
        base = Rt0
    draw_today(C, Rt, v, today_lists, pose, window)
    if host is None:
        draw_direct(C, Rd, v, blocks, keys, strips, sections, pose, window)
    else:  # the C writers' words; the offline model as a check of them
        draw_host(C, Rd, keys, host)
        Rm = L.Raster()
        if CONTEXT:
            Rm.rgb, Rm.z = Rt0.copy(), z0.copy()
        draw_direct(C, Rm, v, blocks, keys, strips, sections, pose, window)
        cov_h = np.abs(Rd.rgb - base).sum(-1) > 1e-6
        cov_m = np.abs(Rm.rgb - base).sum(-1) > 1e-6
        host_vs_model = int((cov_h != cov_m).sum() + (cov_h & cov_m & (np.abs(Rd.rgb - Rm.rgb).sum(-1) > 1e-6)).sum())
    cov_t = np.abs(Rt.rgb - base).sum(-1) > 1e-6
    cov_d = np.abs(Rd.rgb - base).sum(-1) > 1e-6
    both = cov_t & cov_d
    differ = both & (np.abs(Rt.rgb - Rd.rgb).sum(-1) > 1e-6)
    res = dict(today_px=int(cov_t.sum()), direct_px=int(cov_d.sum()), today_only=int((cov_t & ~cov_d).sum()),
               direct_only=int((cov_d & ~cov_t).sum()), colour_differs=int(differ.sum()),
               source='host C writers' if host is not None else 'offline model')
    if host is not None:
        res['host_vs_model_px'] = host_vs_model
    name = f'c{C.course}-{pose["route"]}-{pose["rec"]}-{pose["vw"]}-{pose["yaw"]}{"-ctx" if CONTEXT else ""}'

    def pil(a):
        return Image.fromarray((np.clip(a, 0, 1) * 255).astype(np.uint8))
    diff = np.ones_like(Rt.rgb)
    diff[cov_t & ~cov_d] = (1, 0, 0)
    diff[cov_d & ~cov_t] = (0, 0, 1)
    diff[differ] = (1, 0.6, 0)
    diff[both & ~differ] = (0.75, 0.75, 0.75)
    W, H = L.W // L.SCALE, L.H // L.SCALE
    ys, xs = np.nonzero(cov_t | cov_d)
    gap = 8
    out = Image.new('RGB', (3 * W + 2 * gap, H + 16), (255, 255, 255))
    for k, img in enumerate((Rt.rgb, Rd.rgb, diff)):
        out.paste(pil(img).resize((W, H), Image.BOX), (k * (W + gap), 16))
    d = ImageDraw.Draw(out)
    d.text((4, 2), f'today {res["today_px"]} px', fill=(0, 0, 0))
    d.text((W + gap + 4, 2), f'far direct ({res["source"]}) {res["direct_px"]} px', fill=(0, 0, 0))
    d.text((2 * (W + gap) + 4, 2), f'red today only {res["today_only"]}, blue direct only {res["direct_only"]}, '
           f'orange colour {res["colour_differs"]}', fill=(0, 0, 0))
    path = os.path.join(out_dir, name + '.png')
    out.save(path)
    if len(xs):  # enlarged far area
        x0, x1 = max(0, xs.min() - 16), min(L.W, xs.max() + 17)
        y0, y1 = max(0, ys.min() - 16), min(L.H, ys.max() + 17)
        crops = [pil(a[y0:y1, x0:x1]) for a in (Rt.rgb, Rd.rgb, diff)]
        cw = min(W, max(1, x1 - x0))
        ch = int(round((y1 - y0) * cw / max(1, x1 - x0)))
        big = Image.new('RGB', (3 * cw + 2 * gap, ch), (255, 255, 255))
        for k, c in enumerate(crops):
            big.paste(c.resize((cw, ch), Image.NEAREST), (k * (cw + gap), 0))
        big.save(os.path.join(out_dir, name + '-crop.png'))
    res['path'] = path
    return res


# ---------------------------------------------------------------------------------------------- main
def write_dnf(C, listed, path):
    """The full lists as a DNF of the split set (far_blocks.py's format; blocks most far pixels a face first)."""
    P = C.pixels()
    S = C.S
    lists = [[] for _ in range(S)]
    for i, sig in listed.items():
        m = L.mesh_of(C.pack, i)
        vf, vc, ff, fc = C.pack.meshes[m][:4]
        src = [C.source_face[f] for f in range(ff, ff + fc)]
        val = P[src].astype(np.int64).sum(0) / fc
        for s in np.flatnonzero(sig):
            lists[s].append((-val[s], i))
    lists = [[i for _, i in sorted(l)] for l in lists]
    starts, entries = [], []
    for s in range(S):
        starts.append(len(entries))
        entries.extend(lists[s])
    starts.append(len(entries))
    body = struct.pack(f'<{3 * len(C.points)}f', *C.points.reshape(-1))
    body += struct.pack(f'<{S + 1}I', *starts) + struct.pack(f'<{len(entries)}H', *entries)
    body += b'\0' * ((-len(body)) % 4)
    far = struct.pack('<8I', 0x31464e44, 32 + len(body), C.course, S, C.section_records, len(C.points), len(entries), 0) + body
    open(path, 'wb').write(far)
    return lists


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    flags = [a for a in sys.argv[1:] if a.startswith('--')]
    course, assets, dnf, source, vis, out = int(args[0]), *args[1:6]
    compare_poses = args[6:]
    os.makedirs(out, exist_ok=True)
    C = Course(course, assets, dnf, source, vis)
    C.kappa = screen_sign(C)
    if '--pose-index' in flags:  # the line numbers of the compare poses (for tests/far_direct_host.c), and stop
        by = {(p['route'], p['rec'], p['vw'], p['yaw']): n for n, p in enumerate(C.poses)}
        print('pose-index ' + ' '.join(str(by[tuple(int(x) for x in spec.split(':')[:4])]) for spec in compare_poses))
        return
    P = C.pixels()
    eyes = C.eyes()
    listed = C.full_lists(P)
    print(f'{NAMES[course]}: {len(listed)} far blocks listed (full lists), {C.S} sections, {len(C.poses)} poses; '
          f'margin {MARGIN:g}, gap {GAP}, colour mode {COLOUR}')
    blocks, units, stats = build(C, P, eyes, listed)
    bounds_of(blocks, units)
    keys, header_binding, strips, sections = layout(C, blocks, units, P)
    if SECTION_TA:  # what the budget keeps: blocks and faces no section draws leave the file
        kept = [set(b for b, nv in sec['blocks']) for sec in sections]
        for b, blk in enumerate(blocks):
            for s_ in range(C.S):
                if blk['sections'][s_] and b not in kept[s_]:
                    blk['sections'][s_] = False
        for u in units:
            u['need'] = u['need'] & blocks[u['block']]['sections']
        keep = [k for k, u in enumerate(units) if u['need'].any()]
        renumber = {k: n for n, k in enumerate(keep)}
        units = [units[k] for k in keep]
        for blk in blocks:
            blk['units'] = [renumber[k] for k in blk['units'] if k in renumber]
        # blocks no section draws leave the table (renumbered)
        used = [b for b, blk in enumerate(blocks) if blk['units']]
        new_index = {b: n for n, b in enumerate(used)}
        blocks = [blocks[b] for b in used]
        for u in units:
            u['block'] = new_index[u['block']]
        bounds_of(blocks, units)
        keys, header_binding, strips, sections = layout(C, blocks, units, P)
    blob, parts = serialise(C, blocks, units, keys, header_binding, strips, sections)
    if not COLOUR:
        path = os.path.join(out, FAR_NAME[course])
        open(path, 'wb').write(blob)
        print(f'  {path}: {len(blob)} bytes {parts}')
    full_lists = write_dnf(C, listed, os.path.join(out, dnf_name(course))) if '--write-dnf' in flags else None
    if full_lists is None:
        full_lists = [[] for _ in range(C.S)]
        for i, sig in listed.items():
            for s in np.flatnonzero(sig):
                full_lists[s].append(i)
    verts_total = sum(len(st['verts']) for st in strips)
    tris_total = sum(len(st['verts']) - 2 for st in strips)
    sec_verts = [sum(sp[4] for sp in sec['spans']) for sec in sections]
    sec_heads = [len({sp[1] for sp in sec['spans']}) for sec in sections]
    sec_spans = [len(sec['spans']) for sec in sections]
    unique_spans = len({sp[:4] for sec in sections for sp in sec['spans']})
    print(f'  spans {sum(sec_spans)}, of them distinct {unique_spans}')
    print(f'  units {len(units)} ({dict(stats)}); strips {len(strips)}, {verts_total} vertices, {tris_total} triangles '
          f'({verts_total / max(1, tris_total):.2f} a triangle); headers {len(keys)}')
    print(f'  per section: TA vertices mean {np.mean(sec_verts):.0f} max {max(sec_verts)}; headers mean '
          f'{np.mean(sec_heads):.1f} max {max(sec_heads)}; spans mean {np.mean(sec_spans):.0f} max {max(sec_spans)}')
    # per pose
    today_dnf = L.read_far(os.path.join(assets, L.FAR[course] + '.dnf'))[2]
    T_now = Today(C, today_dnf)
    T_full = Today(C, full_lists)
    rows = []
    for p in C.poses:
        d = pose_direct(C, blocks, keys, strips, sections, p)
        rows.append((d, T_full.pose(p), T_now.pose(p)))
    res = dict(course=NAMES[course], margin=MARGIN, gap=GAP, colour=COLOUR, stats=dict(stats), file=len(blob), parts=parts,
               units=len(units), strips=len(strips), vertices=verts_total, triangles=tris_total, headers=len(keys),
               blocks=len(blocks), section_vertices=summary(sec_verts), section_headers=summary(sec_heads),
               section_spans=summary(sec_spans))
    for name, k, field in (('direct', 0, 'vertices'), ('today_full', 1, 'vertices'), ('today_now', 2, 'vertices'),
                           ('direct_headers', 0, 'headers'), ('today_full_headers', 1, 'headers'),
                           ('today_now_headers', 2, 'headers'), ('direct_spans', 0, 'spans'),
                           ('direct_blocks', 0, 'blocks'), ('direct_clipped', 0, 'clipped'),
                           ('today_full_blocks', 1, 'blocks'), ('today_full_faces', 1, 'faces')):
        res[name] = summary([r[k][field] for r in rows])
    res['clipped_poses'] = int(sum(1 for r in rows if r[0]['clipped']))
    # cost estimates a frame (milliseconds)
    est = {}
    for tag, us in (('direct_asm', US_DIRECT_ASM), ('direct_c', US_DIRECT_C)):
        c = [(r[0]['vertices'] * us + r[0]['headers'] * US_TA + r[0]['spans'] * US_SPAN +
              r[0]['listed'] * US_BLOCK) / 1000 for r in rows]
        est[tag] = summary(c)
    for tag, k in (('today_full', 1), ('today_now', 2)):
        est[tag] = summary([(r[k]['vertices'] + r[k]['headers']) * US_TODAY / 1000 for r in rows])
    res['estimate_ms'] = est
    print(f'  per pose ({len(rows)}): TA vertices direct {res["direct"]["mean"]:.0f}/{res["direct"]["p95"]:.0f}/'
          f'{res["direct"]["max"]:.0f}, today full lists {res["today_full"]["mean"]:.0f}/{res["today_full"]["p95"]:.0f}/'
          f'{res["today_full"]["max"]:.0f}, today (DNF of {assets}) {res["today_now"]["mean"]:.0f}/'
          f'{res["today_now"]["p95"]:.0f}/{res["today_now"]["max"]:.0f}')
    print(f'  headers direct {res["direct_headers"]["mean"]:.1f}/{res["direct_headers"]["p95"]:.0f}/'
          f'{res["direct_headers"]["max"]:.0f}, today full {res["today_full_headers"]["mean"]:.1f}/'
          f'{res["today_full_headers"]["p95"]:.0f}/{res["today_full_headers"]["max"]:.0f}; spans '
          f'{res["direct_spans"]["mean"]:.0f}/{res["direct_spans"]["p95"]:.0f}/{res["direct_spans"]["max"]:.0f}; '
          f'clipped blocks in {res["clipped_poses"]} poses (max {res["direct_clipped"]["max"]:.0f})')
    print('  estimate ms (mean/p95/max): ' + ', '.join(f'{k} {v["mean"]:.2f}/{v["p95"]:.2f}/{v["max"]:.2f}'
                                                       for k, v in est.items()))
    if '--hold-out' in flags:
        res['hold_out'] = []
        for h in [None] + list(range(8)):
            ho = holdout(C, h, listed)
            res['hold_out'].append(ho)
            print(f'  hold-out route {"none (in-sample)" if h is None else h}: missed {ho["missed"]} of {ho["total"]} px-mass '
                  f'({100 * ho["missed"] / max(1, ho["total"]):.2f}%), {ho["missed_pairs"]} face-sections, worst face '
                  f'{ho["worst"]} px; lists alone would miss {ho["list_missed"]}; back faces only {ho["back_only"]}')
    if compare_poses:
        res['compare'] = []
        by = {(p['route'], p['rec'], p['vw'], p['yaw']): (n, p) for n, p in enumerate(C.poses)}
        host = None
        for f in flags:
            if f.startswith('--host='):
                host = read_host(f[7:])
        for spec in compare_poses:
            r, rec, vw, yaw = (int(x) for x in spec.split(':')[:4])
            n, pose = by[(r, rec, vw, yaw)]
            words = None
            if host is not None:
                assert n in host and host[n][0] == pose['section'], (spec, n)
                words = host[n][3]
            cmp_ = compare(C, full_lists, blocks, keys, strips, sections, pose, out, words)
            cmp_['pose'] = spec
            cmp_['section'] = pose['section']
            res['compare'].append(cmp_)
            print(f'  {cmp_["path"]}: section {pose["section"]}, today {cmp_["today_px"]} px, direct '
                  f'({cmp_["source"]}) {cmp_["direct_px"]} px; today only {cmp_["today_only"]}, direct only '
                  f'{cmp_["direct_only"]}, colour differs {cmp_["colour_differs"]}'
                  + (f'; host vs model {cmp_["host_vs_model_px"]} px' if 'host_vs_model_px' in cmp_ else ''))
    json.dump(res, open(os.path.join(out, f'c{course}{"-colour" if COLOUR else ""}.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
