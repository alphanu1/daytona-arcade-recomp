#!/usr/bin/env python3
"""Picture check of the world spans (include/world_spans.h): the depth winners of two simulator runs over one frame
table, today's path and the spans build, pixel by pixel.

usage: check_span_winners.py TODAY.gz SPANS.gz WORLD.dnm [--list N] [--json OUT]

TODAY.gz and SPANS.gz are sim_main.c's SIM_WINNERS files (same frame table, same SIM_DEPTH step): per frame the tick,
the view matrix and per pixel of the 640x480 picture the depth winner (pack face, world or car, list, tie bit), its
binding and its written depth. A pixel is the same when face, list and binding are the same and the depth agrees: to
DEPTH (relative: a face seen at a glancing angle changes its depth by that much inside a pixel) plus what a shift of the face by SHIFT pixels changes there (the largest depth step to a
neighbouring pixel of today's picture: the two paths project a vertex with different float arithmetic, and near the
camera, where world coordinates of thousands cancel to a few units, they differ by up to about 0.01 pixel). Every other pixel is put in the first class that holds:

  tie        both runs wrote the same depth and one of them replaced a triangle of another face at exactly that
             depth: the stream's order alone chose (the spans change the order inside a list).
  silhouette a winner of either run is a face whose side the two paths decide differently in this frame: today's
             path draws a face when the camera is in front of the plane of its supplied normal through its third
             corner (sq_face_side); the spans leave each triangle to the PVR, which culls by the triangle's own
             winding. They differ for a face seen (nearly) edge-on whose triangles do not lie in that plane: a
             supplied normal that is not the triangles', a quad that is not flat. Decided here from the pack and the
             frame's view matrix.
  edge       each run's winner is the other run's winner at a neighbouring pixel: the edge between two faces falls
             on the other side of a pixel centre (the paths' vertex arithmetic differs in the last bits).
  near       the two winners are different faces at the same depth (to the tolerance above): two faces that meet
             at this pixel (an edge, thinner than a pixel on one side) or lie in one plane there; which one a
             picture shows is decided by the last bits of the interpolated depth in both runs.
  crack      one run shows a face and the other what lies behind it (a farther face or nothing), and the nearer face
             is the other run's winner within two pixels: a pixel between two of its triangles or on an edge another
             face's corner lies on, where rounding leaves a pixel centre uncovered. Both paths have them, at
             different pixels (counted per side: "today" is a hole in today's picture).
  speck      the nearer of the two winners holds at most two pixels of the 5x5 around this one in its own picture:
             a face (or the tip of one) smaller than a pixel, which covers a pixel centre in one run and none in the
             other.
  thin       the same face and binding and another depth, where the face is seen edge-on: at most a pixel wide (it
             holds at most 7 of the 5x5 pixels around), or its depth changes by 2 per cent or more to a neighbouring
             pixel. The triangle is a sliver on the screen, and the last bits of its corners decide the depth a
             pixel centre gets.
  depth      the same face and binding, the depth differs by more than the tolerance (a wrong layer or class).
  other      none of these: a different picture.

Exit 0 when no pixel is in "depth" or "other".
"""
import argparse
import gzip
import json
import struct
import sys
from collections import Counter
from pathlib import Path

import numpy as np

W, H = 640, 480
N = W * H
WORLD, PT, TIE = 1 << 24, 1 << 25, 1 << 26
DEPTH = 2.5e-4  # a quarter of the depth step between two layers (NM_LAYER_DEPTH_STEP 1/1024): a wrong layer still fails
SHIFT = 0.05


def frames(path):
    with gzip.open(path, 'rb') as f:
        while True:
            head = f.read(52)
            if len(head) < 52:
                return
            tick = struct.unpack_from('<I', head)[0]
            view = np.frombuffer(head, dtype='<f4', count=12, offset=4).astype(np.float64)
            ids = np.frombuffer(f.read(4 * N), dtype='<u4')
            binding = np.frombuffer(f.read(2 * N), dtype='<u2')
            depth = np.frombuffer(f.read(4 * N), dtype='<f4')
            yield tick, view, ids, binding, depth


class Pack:
    """What the side decisions need of a DNM6 world pack: per face its corners, supplied normal and attribute."""

    def __init__(self, path):
        d = Path(path).read_bytes()
        h = struct.unpack_from('<8I', d, 0)
        nm, nv, nf, nmat = h[2], h[3], h[4], h[5]
        at = 64
        align = 32 if h[0] & 0x80000000 else 4

        def table(count, stride):
            nonlocal at
            at = (at + align - 1) & ~(align - 1)
            start = at
            at += count * stride
            return start
        m_at = table(nm, 64)
        v_at = table(nv, 16)
        f_at = table(nf, 32)
        self.faces = nf
        self.xyz = np.frombuffer(d, dtype='<f4', count=4 * nv, offset=v_at).reshape(nv, 4)[:, :3].astype(np.float64)
        self.face = d[f_at:f_at + 32 * nf]
        self.vertex_first = np.zeros(nf, dtype=np.int64)
        for m in range(nm):
            vf, vc, ff, fc = struct.unpack_from('<4I', d, m_at + 64 * m)
            self.vertex_first[ff:ff + fc] = vf

    def side(self, f, eye):
        """(today draws the front, [the PVR draws triangle t of the front unit], two-sided, degrees off the plane)."""
        idx = struct.unpack_from('<4H', self.face, 32 * f)
        count = self.face[32 * f + 10]
        attribute = struct.unpack_from('<I', self.face, 32 * f + 12)[0]
        n = np.array(struct.unpack_from('<3f', self.face, 32 * f + 16), dtype=np.float64)
        p = self.xyz[self.vertex_first[f] + np.array(idx[:count])]
        sup_front = float(n @ (p[2] - eye)) > 0
        drawn = []
        for t in range(1, count - 1):
            # each triangle is wound by the supplied normal (tools/world_spans.py): its front is the side its own
            # normal has in common with the supplied one
            g = np.cross(p[t] - p[0], p[t + 1] - p[0])
            flip = -1.0 if float(g @ n) > 0 else 1.0
            drawn.append(flip * float(g @ (eye - p[0])) > 0)
        return sup_front, drawn, bool(attribute & (1 << 17))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('today')
    ap.add_argument('spans')
    ap.add_argument('pack')
    ap.add_argument('--list', type=int, default=10)
    ap.add_argument('--json')
    args = ap.parse_args()
    pack = Pack(args.pack)
    total = Counter()
    by_face = {k: Counter() for k in ('silhouette', 'other', 'depth', 'tie')}
    worst = []
    listed = []
    for (t0, view, a, ba, da), (t1, _, b, bb, db) in zip(frames(args.today), frames(args.spans)):
        if t0 != t1:
            raise SystemExit(f'FAIL: frame ticks differ ({t0}, {t1})')
        total['frames'] += 1
        ka, kb = a & ~np.uint32(TIE), b & ~np.uint32(TIE)
        total['pixels'] += N
        total['drawn_pixels'] += int((ka != 0).sum())
        same_face = (ka == kb) & (ba == bb)
        scale = np.maximum(np.abs(da), np.abs(db))
        image = da.reshape(H, W).astype(np.float64)
        padded = np.pad(image, 1, mode='edge')
        step = np.zeros((H, W))
        for dy in (0, 1, 2):
            for dx in (0, 1, 2):
                step = np.maximum(step, np.abs(padded[dy:dy + H, dx:dx + W] - image))
        depth_off = same_face & (np.abs(da.astype(np.float64) - db) > DEPTH * scale + SHIFT * step.reshape(-1))
        diff = ~same_face | depth_off
        nd = int(diff.sum())
        if not nd:
            continue
        total['differ'] += nd
        m = view
        R = np.array([[m[0], m[3], m[6]], [m[1], m[4], m[7]], [m[2], m[5], m[8]]])
        eye = -R.T @ m[9:12]
        where = np.flatnonzero(diff)
        ia, ib = ka.reshape(H, W), kb.reshape(H, W)
        # the other run's winners around each pixel (3x3)
        pa = np.pad(ia, 1, constant_values=0xffffffff)
        pb = np.pad(ib, 1, constant_values=0xffffffff)
        qa = np.pad(ia, 2, constant_values=0xffffffff)
        qb = np.pad(ib, 2, constant_values=0xffffffff)
        cache = {}

        def differs(word):
            """The face of this winner is one whose side the two paths decide differently in this frame."""
            if not word & WORLD:
                return False
            f = int(word & 0xffffff) - 1
            if f not in cache:
                sup_front, drawn, two = pack.side(f, eye)
                # one-sided: today all or nothing by the plane; the spans each triangle by its winding. A two-luma
                # face: the same for the front, and the mirror image for the back.
                cache[f] = (sup_front and not all(drawn)) or (not sup_front and any(drawn))
            return cache[f]
        frame = Counter()
        for p in where:
            y, x = divmod(int(p), W)
            wa, wb = int(ka[p]), int(kb[p])
            if depth_off[p]:
                # the same face on both sides: a sliver (at most a pixel wide here: it holds no more than 7 of the
                # 5x5 pixels, or its depth changes by 2 per cent or more to a neighbouring pixel) is seen edge-on,
                # and its depth across less than a pixel carries the vertex rounding amplified
                kind = 'thin' if int((qa[y:y + 5, x:x + 5] == wa).sum()) <= 7 or step[y, x] >= 0.02 * scale[p] else 'depth'
            elif da[p] == db[p] and ((int(a[p]) | int(b[p])) & TIE):
                kind = 'tie'
            elif differs(wa) or differs(wb):
                kind = 'silhouette'
            elif (pb[y:y + 3, x:x + 3] == wa).any() and (pa[y:y + 3, x:x + 3] == wb).any():
                kind = 'edge'
            elif wa and wb and abs(float(da[p]) - float(db[p])) <= DEPTH * scale[p] + SHIFT * step[y, x]:
                kind = 'near'
            elif da[p] > db[p] and (qb[y:y + 5, x:x + 5] == wa).any():
                kind = 'crack_spans'
            elif db[p] > da[p] and (qa[y:y + 5, x:x + 5] == wb).any():
                kind = 'crack_today'
            elif int(((qa if da[p] > db[p] else qb)[y:y + 5, x:x + 5] == (wa if da[p] > db[p] else wb)).sum()) <= 2:
                kind = 'speck'
            else:
                kind = 'other'
            frame[kind] += 1
            if kind in ('depth', 'other') and len(listed) < 40:
                listed.append(f'tick {t0} ({x},{y}) {kind}: today {wa:#x} binding {int(ba[p])} depth {float(da[p]):.9g}, '
                              f'spans {wb:#x} binding {int(bb[p])} depth {float(db[p]):.9g}; depth step to a neighbour '
                              f'{step[y, x]:.3g}')
            if kind in by_face:
                for word in (wa, wb):
                    if word & WORLD:
                        by_face[kind][int(word & 0xffffff) - 1] += 1
        total.update(frame)
        worst.append((frame['other'] + frame['depth'], nd, t0, dict(frame)))
    worst.sort(reverse=True)
    print(f'{total["frames"]} frames, {total["drawn_pixels"]} drawn pixels; differing {total["differ"]} '
          f'({1e6 * total["differ"] / max(1, total["drawn_pixels"]):.1f} per million): tie {total["tie"]}, '
          f'silhouette {total["silhouette"]}, edge {total["edge"]}, '
          f'near {total["near"]}, crack {total["crack_today"]} (today) + {total["crack_spans"]} (spans), speck {total["speck"]}, thin {total["thin"]}, '
          f'depth {total["depth"]}, other {total["other"]}')
    for bad, nd, tick, kinds in worst[:args.list]:
        print(f'  tick {tick}: {nd} pixels {kinds}')
    for line in listed:
        print('  ' + line)
    for kind in ('silhouette', 'other', 'depth'):
        top = by_face[kind].most_common(args.list)
        if top:
            print(f'  {kind}: {len(by_face[kind])} faces; most pixels: ' + ', '.join(f'face {f} {n}' for f, n in top))
    if args.json:
        Path(args.json).write_text(json.dumps(dict(total=dict(total), worst=[w[1:] for w in worst[:50]],
                                                   faces={k: v.most_common(200) for k, v in by_face.items()})))
    bad = total['other'] + total['depth']
    print('PASS' if not bad else f'FAIL: {bad} pixels are a different picture')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
