#!/usr/bin/env python3
"""Far blocks: split a course's world pack so that what each section of road sees past the arcade's cell
window can be drawn on its own (render only; the cell window and everything gameplay reads stay as they are).

Input: the final world pack (DNM6, 32-byte aligned), its scenery pack (DNV1), the far visibility of
tools/far_visibility.c (one or more .fvs parts covering every section) and the course's route 0 (DNP1).

Each cell mesh is cut into a base mesh (its faces no section lists) and blocks: listed faces grouped by the
sections that see them, at most BLOCK_FACES a block. A strip or a level-of-detail group is never cut. The base
keeps the mesh's index, blocks are appended after every mesh, so world objects and their clock animations
(DNA1, which name meshes by index) are untouched. A cell's instances become its meshes' base and block
instances, contiguous, so the cell window draws exactly the faces it drew before.

Output: the new world pack and scenery pack, and a far file (DNF1):
  u32 magic 'DNF1', size, slot, sections, section_records, records, entries, 0
  f32 x, y, z per route-0 record (records)
  u32 first entry per section, then the end (sections + 1)
  u16 instance per entry (a block instance; the renderer draws it while its cell is not in the window)
  zero padding to 4 bytes.
usage: far_blocks.py world.dnm scenery.dnv route0.dnp section_records out_world out_scenery out_far part.fvs...
"""
import struct
import sys

import numpy as np

import os
GROUP_FACES = int(os.environ.get('FAR_GROUP_FACES', 8))
THRESHOLD = int(os.environ.get('FAR_THRESHOLD', 4))
SECTION_FACES = int(os.environ.get('FAR_SECTION_FACES', 0))  # 0: no budget; else the most pixels first
BLOCK_FACES = int(os.environ.get('FAR_BLOCK_FACES', 32))
BUDGET = int(os.environ.get('FAR_BUDGET', 0))  # faces a section's list may draw (0: all)
OBJECT_FACES = int(os.environ.get('FAR_OBJECT_FACES', 0))  # list whole objects up to N faces (0: faces alone)
VISIBLE_FACES = int(os.environ.get('FAR_VISIBLE_FACES', 0))  # 1: large objects list every face they show
GAP = int(os.environ.get('FAR_GAP', 0))  # list a block through gaps of up to GAP sections
WASTE = float(os.environ.get('FAR_WASTE', 0.2))  # faces drawn in vain a block may add, against what it lists
ALIGN = 32


def u32s(data, at, n):
    return struct.unpack_from(f'<{n}I', data, at)


class Pack:
    def __init__(self, data):
        self.data = data
        h = struct.unpack_from('<8I4i4I', data, 0)
        self.magic, self.size, nm, nv, nf, nmat, ni, ng = h[:8]
        self.crtc, self.render, self.pad = h[8:10], h[10:12], list(h[12:16])
        assert self.magic == 0xb64d4e44, hex(self.magic)  # DNM6, aligned
        off = 64

        def table(count, stride):
            nonlocal off
            off = (off + ALIGN - 1) & ~(ALIGN - 1)
            at = off
            off += count * stride
            return at
        m_at = table(nm, 64); v_at = table(nv, 16); f_at = table(nf, 32)
        mat_at = table(nmat, 32); i_at = table(ni, 112); r_at = table(nv, 2)
        off = (off + 3) & ~3
        g_at = table(ng, 64) if ng else None
        ns, nsi = self.pad[0], self.pad[1]
        if ns:
            off = (off + 31) & ~31
            s_at = table(ns, 32); si_at = table(nsi, 2)
        nl = self.pad[3] >> 16 if self.pad[3] & 4 else 0
        if nl:
            off = (off + 3) & ~3
            l_at = table(nl, 32)
        off = (off + 31) & ~31
        assert off == self.size == len(data), (off, self.size, len(data))
        self.meshes = [list(struct.unpack_from('<4I6f6I', data, m_at + 64 * i)) for i in range(nm)]
        self.vertices = [data[v_at + 16 * i:v_at + 16 * i + 16] for i in range(nv)]
        self.faces = [bytearray(data[f_at + 32 * i:f_at + 32 * i + 32]) for i in range(nf)]
        self.materials = data[mat_at:mat_at + 32 * nmat]
        self.instances = [bytearray(data[i_at + 112 * i:i_at + 112 * i + 112]) for i in range(ni)]
        self.groups = [bytearray(data[g_at + 64 * i:g_at + 64 * i + 64]) for i in range(ng)] if ng else []
        self.strips = [list(struct.unpack_from('<IHHI5I', data, s_at + 32 * i)) for i in range(ns)] if ns else []
        self.strip_indices = list(struct.unpack_from(f'<{nsi}H', data, si_at)) if ns else []
        self.lods = [bytearray(data[l_at + 32 * i:l_at + 32 * i + 32]) for i in range(nl)] if nl else []


def face_indices(face):
    return struct.unpack_from('<4H', face, 0)


def face_count(face):
    return face[10]


def face_group(face):
    return struct.unpack_from('<H', face, 28)[0]


def build(pack, cells, listed):
    """cells: the DNV's (first, count) per cell. listed: per face, a bool array over the sections."""
    nm = len(pack.meshes)
    S = listed.shape[1]
    inst_cell = {}
    for c, (first, count) in enumerate(cells):
        for k in range(first, first + count):
            inst_cell[k] = c
    cell_meshes = {struct.unpack_from('<I', pack.instances[k], 0)[0] for k in inst_cell}
    # units: faces a cut must keep together (a strip, a level-of-detail group)
    parent = list(range(len(pack.faces)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    def union(a, b):
        a, b = find(a), find(b)
        if a != b:
            parent[b] = a
    for s in pack.strips:
        for f in range(s[0] + 1, s[0] + s[1]):
            union(s[0], f)
    for lod in pack.lods:
        first = struct.unpack_from('<I', lod, 0)[0]
        total = sum(struct.unpack_from('<3H', lod, 4))
        for f in range(first + 1, first + total):
            union(first, f)
    # per cell mesh: its blocks (lists of faces) and base
    plan = {}  # mesh -> (base faces, [(block faces, signature)])
    for m in sorted(cell_meshes):
        vf, vc, ff, fc = pack.meshes[m][:4]
        units = {}
        for f in range(ff, ff + fc):
            units.setdefault(find(f), []).append(f)
        base, open_blocks, closed = [], [], []
        for root in sorted(units):
            faces = units[root]
            sig = listed[faces].any(axis=0)
            if not sig.any():
                base.extend(faces)
                continue
            best, best_cost = None, None
            for b in open_blocks:
                if len(b[0]) + len(faces) > BLOCK_FACES:
                    continue
                u = b[1] | sig
                # faces drawn in vain: each side's faces in the sections only the other side lists
                cost = len(b[0]) * int((u & ~b[1]).sum()) + len(faces) * int((u & ~sig).sum())
                if best_cost is None or cost < best_cost:
                    best, best_cost = b, cost
            if best is not None and best_cost <= max(2, WASTE * (len(faces) * int(sig.sum()) + len(best[0]) * int(best[1].sum()))):
                best[0].extend(faces)
                best[1] |= sig
                if len(best[0]) >= BLOCK_FACES:
                    open_blocks.remove(best)
                    closed.append(best)
            else:
                open_blocks.append([list(faces), sig.copy()])
        blocks = closed + open_blocks
        if blocks:
            for b in blocks:
                b[0].sort()
            base.sort()
            plan[m] = (base, blocks)
    unit_of = [find(f) for f in range(len(pack.faces))]
    return plan, inst_cell, unit_of


def write(pack, plan, inst_cell, cells, unit_of):
    nm = len(pack.meshes)
    new_meshes = []  # (source mesh, faces)
    block_mesh = {}  # (mesh, block index) -> new mesh index
    appended = []
    for m in range(nm):
        vf, vc, ff, fc = pack.meshes[m][:4]
        if m in plan:
            base, blocks = plan[m]
            if base:
                new_meshes.append((m, base, None))
                rest = list(enumerate(blocks))
            else:  # every face is listed: the first block keeps the mesh's index
                new_meshes.append((m, blocks[0][0], blocks[0][1]))
                block_mesh[(m, 0)] = m
                rest = list(enumerate(blocks))[1:]
            for k, b in rest:
                appended.append((m, b[0], b[1], k))
        else:
            new_meshes.append((m, list(range(ff, ff + fc)), None))
    for m, faces, sig, k in appended:
        block_mesh[(m, k)] = len(new_meshes)
        new_meshes.append((m, faces, sig))
    # strips and lod groups by first face
    strip_at = {s[0]: i for i, s in enumerate(pack.strips)}
    lod_at = {struct.unpack_from('<I', l, 0)[0]: i for i, l in enumerate(pack.lods)}
    out_v, out_f, out_r, out_g, out_s, out_si, out_l, out_m = [], [], [], [], [], [], [], []
    face_new = {}
    for src, faces, sig in new_meshes:
        vf = pack.meshes[src][0]
        if src in plan:
            used = sorted({vf + i for f in faces for i in face_indices(pack.faces[f])[:face_count(pack.faces[f])]})
        else:  # verbatim: a clock animation (DNA1) checks a mesh's vertex count
            used = list(range(vf, vf + pack.meshes[src][1]))
        local = {v: i for i, v in enumerate(used)}
        v_first, f_first, g_first, s_first, l_first = len(out_v), len(out_f), len(out_g), len(out_s), len(out_l)
        seen = {}
        for i, v in enumerate(used):
            out_v.append(pack.vertices[v])
            key = pack.vertices[v][:12]
            out_r.append(seen.setdefault(key, i))
        pos = np.array([struct.unpack_from('<3f', pack.vertices[v], 0) for v in used], dtype=np.float32)
        # face groups: a base mesh keeps its old groups (less the faces its blocks took); a block packs whole
        # units, ordered by their old (spatial) group, into groups of at most GROUP_FACES faces. Only the
        # bounds are read (the renderer evaluates no normal cone): a new group has no cone.
        members = {}
        if sig is None:
            for f in faces:
                members.setdefault(('old', face_group(pack.faces[f])), []).append(f)
            order = sorted(members, key=lambda k: k[1])
        else:
            units = {}
            for f in faces:
                units.setdefault(unit_of[f], []).append(f)
            current, n = [], 0
            for u in sorted(units, key=lambda u: (face_group(pack.faces[units[u][0]]), units[u][0])):
                if current and n + len(units[u]) > GROUP_FACES:
                    members[('new', len(members))] = current
                    current, n = [], 0
                current = current + units[u]
                n += len(units[u])
            if current:
                members[('new', len(members))] = current
            order = list(members)
        face_group_new = {}
        for key in order:
            pts = np.array([struct.unpack_from('<3f', pack.vertices[vf + i], 0)
                            for f in members[key] for i in face_indices(pack.faces[f])[:face_count(pack.faces[f])]],
                           dtype=np.float32)
            rec = bytearray(pack.groups[key[1]]) if key[0] == 'old' else bytearray(64)
            struct.pack_into('<6f', rec, 0, *pts.min(0), *pts.max(0))
            for f in members[key]:
                face_group_new[f] = len(out_g)
            out_g.append(rec)
        for f in faces:
            face = bytearray(pack.faces[f])
            idx = list(face_indices(face))
            for c in range(face_count(face)):
                idx[c] = local[vf + idx[c]]
            struct.pack_into('<4H', face, 0, *idx)
            struct.pack_into('<H', face, 28, face_group_new[f])
            face_new[f] = len(out_f)
            out_f.append(face)
            if f in strip_at:
                s = pack.strips[strip_at[f]]
                ind = pack.strip_indices[s[3]:s[3] + s[2]]
                out_s.append([face_new[f], s[1], s[2], len(out_si)] + [0] * 5)
                out_si.extend(local[vf + i] for i in ind)
            if f in lod_at:
                rec = bytearray(pack.lods[lod_at[f]])
                struct.pack_into('<I', rec, 0, face_new[f])
                out_l.append(rec)
        mesh = list(pack.meshes[src])
        mesh[0:4] = [v_first, len(used), f_first, len(faces)]
        mesh[4:10] = [*pos.min(0), *pos.max(0)]
        nl = len(out_l) - l_first
        mesh[11:16] = [g_first, len(out_g) - g_first, s_first, len(out_s) - s_first,
                       (l_first if nl else 0) | (nl << 16)]
        out_m.append(mesh)
    # instances: each cell's instances become their meshes' base and block instances
    inst = []
    cell_ranges = []
    block_instances = []  # (instance index, cell, signature, faces)
    for c, (first, count) in enumerate(cells):
        start = len(inst)
        for k in range(first, first + count):
            rec = pack.instances[k]
            m = struct.unpack_from('<I', rec, 0)[0]
            if m in plan:
                base, blocks = plan[m]
                ids = ([m] if base else []) + [block_mesh[(m, j)] for j in range(len(blocks))]
                for j, mid in enumerate(ids):
                    r = bytearray(rec)
                    struct.pack_into('<I', r, 0, mid)
                    b = j - 1 if base else j
                    if b >= 0:
                        block_instances.append((len(inst), c, blocks[b][1], blocks[b][0]))
                    inst.append(r)
            else:
                inst.append(bytearray(rec))
        cell_ranges.append((start, len(inst) - start))
    cell_instances = len(inst)
    inst.extend(bytearray(r) for k, r in enumerate(pack.instances) if k not in inst_cell)
    # serialize
    parts = []
    off = 64

    def put(blob, align=ALIGN):
        nonlocal off
        pad = (-off) % align
        parts.append(b'\0' * pad + blob)
        off += pad + len(blob)
    put(b''.join(struct.pack('<4I6f6I', *m) for m in out_m))
    put(b''.join(out_v))
    put(b''.join(bytes(f) for f in out_f))
    put(pack.materials)
    put(b''.join(bytes(i) for i in inst))
    put(struct.pack(f'<{len(out_r)}H', *out_r))
    put(b'', 4)
    if out_g:
        put(b''.join(bytes(g) for g in out_g))
    if out_s:
        put(b'', 32)
        put(b''.join(struct.pack('<IHHI5I', *s) for s in out_s))
        put(struct.pack(f'<{len(out_si)}H', *out_si))
    if out_l:
        put(b'', 4)
        put(b''.join(bytes(l) for l in out_l))
    put(b'', 32)
    pad = list(pack.pad)
    pad[0], pad[1] = len(out_s), len(out_si)
    header = struct.pack('<8I4i4I', pack.magic, off, len(out_m), len(out_v), len(out_f), len(pack.materials) // 32,
                         len(inst), len(out_g), *pack.crtc, *pack.render, *pad)
    return header + b''.join(parts), cell_ranges, cell_instances, block_instances


def main():
    world, scenery, route, section, out_world, out_scenery, out_far = sys.argv[1:8]
    parts = sys.argv[8:]
    section = int(section)
    pack = Pack(open(world, 'rb').read())
    dnv = bytearray(open(scenery, 'rb').read())
    h = list(struct.unpack_from('<8I', dnv, 0))
    cells = [struct.unpack_from('<2H', dnv, 32 + 628 + 4 * c) for c in range(256)]
    rdata = open(route, 'rb').read()
    rh = struct.unpack_from('<8I', rdata, 0)
    records = rh[4]
    xz = [struct.unpack_from('<3f', rdata, 32 + 28 * i) for i in range(records)]
    S = (records + section - 1) // section
    F = len(pack.faces)
    covered = np.zeros(S, dtype=bool)
    pixels = np.zeros((F, S), dtype=np.uint8)
    for p in parts:
        d = open(p, 'rb').read()
        magic, faces, first, end = struct.unpack_from('<4I', d, 0)
        assert magic == 0x32535646 and faces == F
        for s in range(first, end):
            pixels[:, s] = np.maximum(pixels[:, s], np.frombuffer(d, np.uint8, F, 16 + (s - first) * F))
            covered[s] = True
    listed = pixels >= THRESHOLD
    if SECTION_FACES:
        for s in range(S):
            idx = np.flatnonzero(listed[:, s])
            if len(idx) > SECTION_FACES:
                keep = idx[np.argsort(-pixels[idx, s], kind='stable')[:SECTION_FACES]]
                listed[:, s] = False
                listed[keep, s] = True
    if OBJECT_FACES:
        # an object (faces of one cell mesh joined by shared corner positions) up to OBJECT_FACES faces is listed
        # whole where any of its faces is: no part of a building or a rock floats without the rest
        cell_meshes = {struct.unpack_from('<I', pack.instances[k], 0)[0] for c, (first, count) in enumerate(cells)
                       for k in range(first, first + count)}
        grown = 0
        for m in cell_meshes:
            vf, vc, ff, fc = pack.meshes[m][:4]
            parent = list(range(fc))
            def find(a):
                while parent[a] != a:
                    parent[a] = parent[parent[a]]; a = parent[a]
                return a
            owner = {}
            for f in range(ff, ff + fc):
                face = pack.faces[f]
                for q in face_indices(face)[:face_count(face)]:
                    key = bytes(pack.vertices[vf + q][:12])
                    if key in owner:
                        a, b = find(owner[key]), find(f - ff)
                        if a != b: parent[b] = a
                    else:
                        owner[key] = f - ff
            comps = {}
            for f in range(fc):
                comps.setdefault(find(f), []).append(ff + f)
            for faces in comps.values():
                if len(faces) > OBJECT_FACES:
                    # a large surface (terrain, a canyon wall): every face it shows where the whole shows enough,
                    # so that a wall of small faces leaves no holes for the sky
                    if VISIBLE_FACES:
                        whole = pixels[faces].astype(np.int64).sum(axis=0) >= THRESHOLD
                        add = (pixels[faces] > 0) & whole[None, :]
                        grown += int((add & ~listed[faces]).sum())
                        listed[faces] |= add
                    continue
                any_s = listed[faces].any(axis=0)
                grown += int((any_s[None, :] & ~listed[faces]).sum())
                listed[faces] |= any_s
        print(f'  objects up to {OBJECT_FACES} faces listed whole: +{grown} face-sections')
    mass = pixels.astype(np.int64)
    print(f'  listed faces cover {100 * (mass * listed).sum() / max(1, mass.sum()):.1f}% of the far pixel mass '
          f'(threshold {THRESHOLD}, section budget {SECTION_FACES or "none"})')
    assert covered.all(), 'missing sections'
    plan, inst_cell, unit_of = build(pack, cells, listed)
    blob, cell_ranges, cell_instances, block_instances = write(pack, plan, inst_cell, cells, unit_of)
    new = Pack(blob)
    inst_mesh = [struct.unpack_from('<I', r, 0)[0] for r in new.instances]
    open(out_world, 'wb').write(blob)
    for c, (first, count) in enumerate(cell_ranges):
        struct.pack_into('<2H', dnv, 32 + 628 + 4 * c, first, count)
    h[5] = cell_instances
    struct.pack_into('<8I', dnv, 0, *h)
    open(out_scenery, 'wb').write(dnv)
    # far file: per section, the block instances it lists
    # per section: its blocks, most far pixels a face first; with BUDGET, only while their faces fit
    # steady lists: a block seen before and after a short gap (GAP sections or fewer, the course is a loop) is
    # listed through it, and its priority is the mean over each run of sections that list it, so that the
    # budget keeps or drops it for the whole run instead of section by section
    run_value = {}
    for i, c, sig, faces in block_instances:
        if GAP and sig.any() and not sig.all():
            on = np.flatnonzero(sig)
            for a, b in zip(on, np.roll(on, -1)):
                gap = (b - a - 1) % S
                if 0 < gap <= GAP:
                    for k in range(1, gap + 1):
                        sig[(a + k) % S] = True
        value = mass[faces].sum(axis=0) / len(faces)
        rv = np.zeros(S)
        if sig.all():
            rv[:] = value.mean()
        elif sig.any():
            start = int(np.flatnonzero(~sig)[0])
            k = 0
            while k < S:
                at = (start + k) % S
                if not sig[at]:
                    k += 1
                    continue
                run = []
                while k < S and sig[(start + k) % S]:
                    run.append((start + k) % S); k += 1
                rv[run] = value[run].mean()
        run_value[i] = rv
    # with BUDGET, whole runs: the most valuable run first, kept only where every section of it has room, so a
    # block is never dropped in the middle of what it is listed for
    runs = []
    for i, c, sig, faces in block_instances:
        if not sig.any():
            continue
        if sig.all():
            runs.append((run_value[i][0], i, len(faces), list(range(S))))
            continue
        start = int(np.flatnonzero(~sig)[0]); k = 0
        while k < S:
            if not sig[(start + k) % S]:
                k += 1; continue
            run = []
            while k < S and sig[(start + k) % S]:
                run.append((start + k) % S); k += 1
            runs.append((run_value[i][run[0]], i, len(faces), run))
    runs.sort(key=lambda r: -r[0])
    used = np.zeros(S, dtype=np.int64)
    chosen = [[] for _ in range(S)]
    for value, i, n, run in runs:
        if BUDGET and (used[run] + n > BUDGET).any():
            continue
        used[run] += n
        for s in run:
            chosen[s].append((value, i))
    lists = [[i for v, i in sorted(chosen[s], key=lambda t: -t[0])] for s in range(S)]
    far_points = [sum(new.meshes[inst_mesh[i]][1] for i in lists[s]) for s in range(S)]
    far_faces = [sum(new.meshes[inst_mesh[i]][3] for i in lists[s]) for s in range(S)]
    capacity = max(far_points) * 32 + max(far_faces) * 4
    starts, entries = [], []
    for s in range(S):
        starts.append(len(entries))
        entries.extend(lists[s])
    starts.append(len(entries))
    body = struct.pack(f'<{3 * records}f', *[v for p in xz for v in p])
    body += struct.pack(f'<{S + 1}I', *starts) + struct.pack(f'<{len(entries)}H', *entries)
    body += b'\0' * ((-len(body)) % 4)
    far = struct.pack('<8I', 0x31464e44, 32 + len(body), h[2], S, section, records, len(entries), 0) + body
    open(out_far, 'wb').write(far)
    if os.environ.get('FAR_DUMP'):  # block of each source face (-1: base) and each block's sections
        block_of = np.full(F, -1, dtype=np.int32); sigs = []
        for m in sorted(plan):
            for faces, sig in plan[m][1]:
                block_of[faces] = len(sigs); sigs.append(sig)
        sigs = np.array(sigs)  # what the lists draw: a block's sections where its instance is kept
        for s in range(S):
            sigs[:, s] = False
        inst_faces = {i: faces for i, c, sig, faces in block_instances}
        for s in range(S):
            for i in lists[s]:
                sigs[block_of[inst_faces[i][0]], s] = True
        np.savez(os.environ['FAR_DUMP'], block_of=block_of, sigs=sigs, listed=listed)
    blocks = sum(len(b) for _, b in plan.values())
    exact = listed.sum(axis=0)
    drawn = np.array(far_faces, dtype=float)
    print(f'  faces per section: listed mean {exact.mean():.0f} max {exact.max()}; drawn by blocks mean {drawn.mean():.0f} max {drawn.max():.0f} (x{drawn.sum()/max(1,exact.sum()):.2f})')
    print(f'{world}: {len(plan)} of {len(set(struct.unpack_from("<I", pack.instances[k], 0)[0] for k in inst_cell))} '
          f'cell meshes cut into {blocks} blocks; faces listed {int(listed.any(axis=1).sum())}; '
          f'pack {pack.size} -> {len(blob)} bytes; far file {len(far)} bytes, {len(entries)} entries, '
          f'{S} sections (entries per section max {max(len(l) for l in lists)})')
    print(f'  heap: pack +{(len(blob) - pack.size) // 1024} KB, far file {len(far) // 1024} KB, frame capacity up to '
          f'+{capacity // 1024} KB ({max(far_points)} points, {max(far_faces)} faces): '
          f'+{(len(blob) - pack.size + len(far) + capacity) // 1024} KB at most')


if __name__ == '__main__':
    main()
