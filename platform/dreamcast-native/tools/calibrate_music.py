#!/usr/bin/env python3
"""Measure recipes/music-capture.tsv: how vgmrips recorded each track, for tools/render_music.cpp.

    python3 -I calibrate_music.py RENDER_MUSIC SOUND_DIR ARCHIVE.zip WORK_DIR [TRACK...] > music-capture.tsv
    python3 -I calibrate_music.py --sections VGM_DIR ARCHIVE.zip MUSIC.afbm > music-rom.afbm

RENDER_MUSIC: the render_music binary (recipes/build_music.sh --from-rom builds it; --keep-tools keeps it).
SOUND_DIR: tools/extract_sound_roms.py's output. ARCHIVE.zip: vgmrips' Daytona USA pack (build_music.sh's
archive). The command of each track is include/audio/music_map.h's.

For each track the board plays its command after DELAY samples (0 to 37 ticks of the music timer, one tick
apart, then the best tick at 3-sample steps), over the recording's first SECONDS; its music-chip writes are
matched with the log's (slot, register, value), the slots rotated so the first key-ons agree (ROTATE). The
score is the writes that do not match plus the matched ones more than 2 ms from the log once ORIGIN (the median
offset) is applied (a percussion pulse in the wrong tick), then the sum of the distances. TOTAL and LOOP are the log's header values. Prints the TSV on stdout; progress on
stderr. Timings only: the output holds no ROM data and nothing from the logs but their lengths and these fits.

--sections: the song cuts of MUSIC.afbm (its section lines, in ms of the logs) moved onto the renders in
VGM_DIR (render_music's "NN TITLE.vgm" made with that table): each cut keeps the same key-ons on either side
(afx_vgm assigns a note to the section its key-on tick falls in) and its distance to the next key-on, which a
render may have a few ms off the log. Prints those section lines (recipes/music-rom.afbm).
"""
import difflib, gzip, os, re, statistics, struct, subprocess, sys, zipfile
from concurrent.futures import ProcessPoolExecutor

SECONDS = 30
TICK = 44100 * 9216 / 8000000  # the music timer (timer B, 8 MHz / 9216) in samples


def writes(data):
    """(time, slot, register, value) of every MultiPCM register write of a VGM, slots 0..27."""
    i = 0x34 + struct.unpack_from("<I", data, 0x34)[0]
    t, slot, reg, out = 0, -1, 0, []
    while i < len(data):
        c = data[i]
        if c == 0x66:
            break
        if c == 0x67:
            i += 7 + (struct.unpack_from("<I", data, i + 3)[0] & 0x7fffffff)
            continue
        if c == 0x61: t += struct.unpack_from("<H", data, i + 1)[0]; i += 3
        elif c == 0x62: t += 735; i += 1
        elif c == 0x63: t += 882; i += 1
        elif 0x70 <= c < 0x80: t += (c & 15) + 1; i += 1
        elif c == 0xc3: i += 4
        elif c == 0xb5:
            port, v = data[i + 1], data[i + 2]; i += 3
            if port == 1: slot = -1 if (v & 7) == 7 else (v & 31) - (v & 31) // 8
            elif port == 2: reg = v
            elif port == 0 and slot >= 0: out.append((t, slot, reg, v))
        else:
            raise ValueError(f"VGM command {c:02x}")
    return out


def first_key_on(w):
    return next(s for _, s, r, v in w if r == 4 and v & 128)


def score(ref, ours):
    """(score, origin, rotate, matched, spread) of our writes against the log's."""
    rotate = (first_key_on(ref) - first_key_on(ours)) % 28
    a = [(s, r, v) for _, s, r, v in ref]
    b = [((s + rotate) % 28, r, v) for _, s, r, v in ours]
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    pairs = [(ref[m.a + k][0], ours[m.b + k][0]) for m in sm.get_matching_blocks() for k in range(m.size)]
    if not pairs:
        return (len(ref) + len(ours), 0, rotate, 0, 0)
    origin = round(statistics.median(x - y for x, y in pairs))
    late = sum(1 for x, y in pairs if abs(x - y - origin) > 88)
    spread = sum(abs(x - y - origin) for x, y in pairs)
    return (len(ref) - len(pairs) + len(ours) - len(pairs) + late, origin, rotate, len(pairs), spread)


def probe(job):
    render, sound, work, track, command, delay, window, ref = job
    path = os.path.join(work, f"{track}-{delay}.vgm")
    subprocess.run([render, sound, "-", path, f"{command:02x}", str(delay), "0", "0", str(window)], check=True)
    ours = writes(open(path, "rb").read())
    os.remove(path)
    return delay, score(ref, ours)


def calibrate(render, sound, work, track, command, data, pool):
    total = struct.unpack_from("<I", data, 0x18)[0]
    loop = total - struct.unpack_from("<I", data, 0x20)[0] if struct.unpack_from("<I", data, 0x1c)[0] else 0
    window = min(total, SECONDS * 44100)
    ref = [w for w in writes(data) if w[0] < window - 2000]
    # Ours is rendered from origin 0 over a window long enough for the latest origin tried.
    jobs = lambda delays: [(render, sound, work, track, command, d, window + 30000, ref) for d in delays]
    coarse = dict(pool.map(probe, jobs([round(k * TICK) for k in range(38)])))
    best = min(coarse, key=lambda d: (coarse[d][0], coarse[d][4]))
    fine = dict(pool.map(probe, jobs(range(max(0, best - 51), best + 52, 3))))
    fine.update(coarse)
    best = min(fine, key=lambda d: (fine[d][0], fine[d][4]))
    s, origin, rotate, matched, spread = fine[best]
    print(f"{track}: delay {best} rotate {rotate} origin {origin}: {matched}/{len(ref)} writes matched, "
          f"score {s}, mean |dt| {spread / max(1, matched):.1f} samples", file=sys.stderr)
    return best, rotate, origin, total, loop


def ms(samples):
    return (samples * 1000 + 22050) // 44100  # afx_vgm's tick


def move_cut(cut, pairs):
    """A log cut (ms) on the render's ticks: the same key-ons before and after it, the same gap to the next."""
    near = [(a, b) for a, b in pairs if abs(a - cut) < 2000]
    before = [b for a, b in near if a < cut]
    after = sorted((a, b) for a, b in near if a >= cut)
    lo = max(before) + 1 if before else 0
    hi = min(b for _, b in after) if after else 1 << 31
    want = cut + after[0][1] - after[0][0] if after else cut
    if lo > hi:
        raise SystemExit(f"cut {cut}: key-ons on both sides change order in the render")
    return min(max(want, lo), hi)


def sections(vgm_dir, archive, afbm):
    renders = {int(n[:2]): os.path.join(vgm_dir, n) for n in os.listdir(vgm_dir) if n.endswith(".vgm")}
    logs = {}
    with zipfile.ZipFile(archive) as z:
        for name in z.namelist():
            if name.endswith(".vgz"):
                logs[int(name[:2])] = gzip.decompress(z.read(name))
    pairs = {}
    print("# The song cuts of recipes/music.afbm on the renders of recipes/build_music.sh --from-rom (ms), made by")
    print("# tools/calibrate_music.py --sections; build_music.sh --from-rom puts them in place of music.afbm's.")
    for line in open(afbm):
        f = line.split()
        if not f or f[0] != "section":
            continue
        number = int(f[1][1:])
        if number not in pairs:
            ref = writes(logs[number]); ours = writes(open(renders[number], "rb").read())
            sm = difflib.SequenceMatcher(None, [w[1:] for w in ref], [w[1:] for w in ours], autojunk=False)
            pairs[number] = [(ms(ref[m.a + k][0]), ms(ours[m.b + k][0])) for m in sm.get_matching_blocks()
                             for k in range(m.size) if ref[m.a + k][2] == 4 and ref[m.a + k][3] & 128]
        out = f[:3] + [str(move_cut(int(v), pairs[number])) for v in f[3:5]]
        for x in f[5:]:
            key, _, v = x.partition("=")
            out.append(f"{key}={move_cut(int(v), pairs[number])}" if key == "overlap" else x)
        print(" ".join(out))


def main():
    if len(sys.argv) == 5 and sys.argv[1] == "--sections":
        return sections(*sys.argv[2:5])
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    render, sound, archive, work = (os.path.abspath(p) for p in sys.argv[1:5])
    only = set(sys.argv[5:])
    here = os.path.dirname(os.path.abspath(__file__))
    header = open(os.path.join(here, "..", "include", "audio", "music_map.h")).read()
    commands = {int(t): int(c, 16) & 0xff for c, t, _ in re.findall(r"\{0x(ae10[0-9a-f]{2}), (\d+), ([01])\}", header)}
    os.makedirs(work, exist_ok=True)
    print("# track\tcommand\tdelay\trotate\torigin\ttotal\tloop\ttitle")
    with zipfile.ZipFile(archive) as z, ProcessPoolExecutor() as pool:
        for name in sorted(n for n in z.namelist() if n.endswith(".vgz")):
            number, title = int(name[:2]), name[3:-4]
            track = f"t{number:02d}"
            if only and track not in only:
                continue
            delay, rotate, origin, total, loop = calibrate(render, sound, work, track, commands[number],
                                                           gzip.decompress(z.read(name)), pool)
            print(f"{track}\t{commands[number]:02x}\t{delay}\t{rotate}\t{origin}\t{total}\t{loop}\t{title}", flush=True)


if __name__ == "__main__":
    main()
