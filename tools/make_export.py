#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
# A rekordbox-style USB export for tests: PIONEER/rekordbox/export.pdb (DeviceSQL pages: tracks, artists, keys,
# playlists) and PIONEER/USBANLZ/.../ANLZ0000.DAT (beat grid, memory points, path), laid out as crate-digger
# describes them and as Foton's RekordboxPDB.swift / RekordboxANLZ.swift read them. Made up tracks only. The files in
# Contents are empty, or with --audio SECONDS real MP3s (ffmpeg, 160 kb/s): a beep on every beat of the grid (higher on
# the bar's first) for the track's first SECONDS, to hear the sound keep to the grid.
#   tools/make_export.py OUTDIR [--many N] [--audio SECONDS]
import math
import os
import struct
import subprocess
import sys

PAGE = 4096

# id, title, artist, key, bpm, seconds, grid: list of (from_beat, bpm) tempo segments, memory points (beats)
TRACKS = [
    (1, "Acid Rain", "Foton Decks", "8A", 128.0, 360, None, [1, 65, 129]),
    (2, "Warehouse Tool", "Foton Decks", "Am", 124.0, 420, None, [33]),
    (3, "Peak Time Driver", "Ñandú & Co", "F#m", 132.0, 300, None, []),
    (4, "Breaks Roller", "Foton Decks", "11B", 136.0, 330, None, [17, 49]),
    (5, "Deep Hour", "Élan Vital", "Db", 118.5, 480, None, [1]),
    (6, "Trance Lift", "Foton Decks", "2A", 138.0, 390, None, []),
    (7, "Tempo Shift (Edit)", "Grid Tester", "C", 120.0, 240, [(1, 120.0), (129, 126.0), (257, 128.25)], [129]),
    (8, "Café del Ritmo", "Foton Decks", "Gm", 174.0, 200, None, [65]),
    (9, "No Grid Interlude", "Foton Decks", "", 0.0, 95, "none", []),
    (10, "Minimal Loop", "Foton Decks", "5A", 126.0, 540, None, [1, 257]),
]
PLAYLISTS = [  # id, parent, sort, folder, name, track ids
    (1, 0, 0, 0, "Warm Up", [5, 2, 1]),
    (2, 0, 1, 1, "Peak", []),
    (3, 2, 0, 0, "Bangers", [3, 7, 6, 8]),
    (4, 0, 2, 0, "All Night", [1, 2, 3, 4, 5, 6, 7, 8, 9, 10]),
]


def dstring(s):
    """DeviceSQL string: short ASCII when it can, else long UTF-16LE"""
    try:
        b = s.encode("ascii")
        if len(b) <= 126:
            return bytes([((len(b) + 1) << 1) | 1]) + b
    except UnicodeEncodeError:
        pass
    u = s.encode("utf-16-le")
    return bytes([0x90]) + struct.pack("<H", len(u) + 4) + b"\x00" + u


def track_row(t, artist_id, key_id, anlz):
    tid, title, _, _, bpm, secs = t[:6]
    strings = [""] * 21
    strings[14] = anlz
    strings[17] = title
    strings[19] = "%s.mp3" % title
    strings[20] = "/Contents/%s.mp3" % title
    head = bytearray(0x5E + 42)
    struct.pack_into("<HHI", head, 0, 0x24, 0, 0x000C0700)
    struct.pack_into("<I", head, 0x08, 44100)
    struct.pack_into("<I", head, 0x20, key_id)
    struct.pack_into("<I", head, 0x30, 320)
    struct.pack_into("<I", head, 0x38, int(round(bpm * 100)))
    struct.pack_into("<I", head, 0x44, artist_id)
    struct.pack_into("<I", head, 0x48, tid)
    struct.pack_into("<H", head, 0x54, secs)
    body = bytearray()
    for i, s in enumerate(strings):
        struct.pack_into("<H", head, 0x5E + 2 * i, len(head) + len(body))
        body += dstring(s)
    return bytes(head + body)


def artist_row(aid, name):
    row = bytearray(10)
    struct.pack_into("<HHIBB", row, 0, 0x60, 0, aid, 3, 10)
    return bytes(row + dstring(name))


def key_row(kid, name):
    return struct.pack("<II", kid, kid) + dstring(name)


def pl_tree_row(p):
    pid, parent, sort, folder, name, _ = p
    return struct.pack("<IIIII", parent, 0, sort, pid, folder) + dstring(name)


def pl_entry_row(index, track, pl):
    return struct.pack("<III", index, track, pl)


def pages_for(rows, ptype, first_index):
    """rows into data pages (rows from the heap's start, the row index at the page's end)"""
    pages, cur = [], []
    def room(rs):
        heap = sum((len(r) + 3) & ~3 for r in rs)
        groups = (len(rs) + 15) // 16
        return 0x28 + heap + groups * 0x24 <= PAGE
    for r in rows:
        if cur and not room(cur + [r]):
            pages.append(cur)
            cur = []
        cur.append(r)
    pages.append(cur)
    out = []
    for n, rs in enumerate(pages):
        p = bytearray(PAGE)
        idx = first_index + n
        nxt = idx + 1 if n + 1 < len(pages) else 0x3FFFFFF
        struct.pack_into("<IIII", p, 0, 0, idx, ptype, nxt)
        p[0x18] = len(rs) & 0xFF
        p[0x1B] = 0x34                     # a data page
        struct.pack_into("<H", p, 0x22, len(rs) if len(rs) > 255 else 0x1FFF)
        heap = 0
        for k, r in enumerate(rs):
            p[0x28 + heap:0x28 + heap + len(r)] = r
            g, j = divmod(k, 16)
            base = PAGE - g * 0x24
            struct.pack_into("<H", p, base - 6 - 2 * j, heap)
            flags = struct.unpack_from("<H", p, base - 4)[0] | (1 << j)
            struct.pack_into("<H", p, base - 4, flags)
            heap += (len(r) + 3) & ~3
        out.append(bytes(p))
    return out


def grid_of(t):
    _, _, _, _, bpm, secs, segs = t[:7]
    if segs == "none":
        return []
    segs = segs or [(1, bpm)]
    beats, time, beat, k = [], 0.0, 1, 0
    while time < secs * 1000:
        if k + 1 < len(segs) and beat >= segs[k + 1][0]:
            k += 1
        b = segs[k][1]
        beats.append(((beat - 1) % 4 + 1, int(round(b * 100)), int(time)))
        time += 60000.0 / b
        beat += 1
    return beats


def beeps(t, path, seconds):
    """an MP3 of the grid's beats: 30 ms of sine (1760 Hz on the bar's first beat, 880 on the others)"""
    rate = 44100
    n = int(min(seconds, t[5]) * rate)
    pcm = bytearray(4 * n)
    blip = {}
    for f in (880, 1760):
        b = bytearray()
        for i in range(int(0.03 * rate)):
            v = int(12000 * math.sin(2 * math.pi * f * i / rate) * (1 - i / (0.03 * rate)))
            b += struct.pack("<hh", v, v)
        blip[f] = bytes(b)
    for bar, _, ms in grid_of(t):
        at = int(ms * rate / 1000) * 4
        if at >= len(pcm):
            break
        b = blip[1760 if bar == 1 else 880][:len(pcm) - at]
        pcm[at:at + len(b)] = b
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "s16le", "-ar", str(rate), "-ac", "2", "-i", "-",
                    "-c:a", "libmp3lame", "-b:a", "160k", path], input=bytes(pcm), check=True)


def anlz(t, path):
    grid = grid_of(t)
    secs = []
    ppth = ("/Contents/%s.mp3" % t[1]).encode("utf-16-be") + b"\x00\x00"
    secs.append(b"PPTH" + struct.pack(">III", 16, 16 + len(ppth), len(ppth)) + ppth)
    pqtz = b"".join(struct.pack(">HHI", bar, bpm100, ms) for bar, bpm100, ms in grid)
    secs.append(b"PQTZ" + struct.pack(">IIIII", 24, 24 + len(pqtz), 0, 0x00800000, len(grid)) + pqtz)
    # PWAV: the preview waveform, 400 columns (low 5 bits the height, high 3 the whiteness): a made-up envelope,
    # quiet intro, a break at half way, louder after it, a beat's pulse in it
    n = 400
    wav = bytearray(n)
    for c in range(n):
        x = c / n
        h = 6 + int(18 * min(1.0, x * 6)) if x < 0.45 or x > 0.55 else 5
        h += (c * 7 + t[0] * 3) % 6 + (4 if x > 0.55 else 0)
        wav[c] = min(31, h) | (((c + t[0]) % 5) << 5)
    secs.append(b"PWAV" + struct.pack(">IIII", 0x14, 0x14 + n, n, 0x10000) + bytes(wav))
    for hot in (0, 1):
        cues = []
        for n, beat in enumerate(t[7] if hot == 0 else [65]):
            if beat > len(grid):
                continue
            e = bytearray(0x38)
            e[0:4] = b"PCPT"
            struct.pack_into(">III", e, 4, 0x1C, 0x38, hot and n + 1)
            struct.pack_into(">I", e, 16, 4)
            struct.pack_into(">I", e, 20, 0x10000)
            struct.pack_into(">HH", e, 24, 0xFFFF, 0xFFFF)
            e[28] = 1
            struct.pack_into(">H", e, 30, 0x3E8)
            struct.pack_into(">II", e, 32, grid[beat - 1][2], 0xFFFFFFFF)
            cues.append(bytes(e))
        body = b"".join(cues)
        secs.append(b"PCOB" + struct.pack(">IIIHHI", 0x18, 0x18 + len(body), hot, 0, len(cues), 0xFFFFFFFF) + body)
    data = b"".join(secs)
    head = b"PMAI" + struct.pack(">II", 0x1C, 0x1C + len(data)) + bytes(0x1C - 12)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(head + data)


def main():
    out = sys.argv[1]
    audio = float(sys.argv[sys.argv.index("--audio") + 1]) if "--audio" in sys.argv else 0
    tracks = list(TRACKS)
    if "--many" in sys.argv:                 # many more tracks: pages chained, the index grown
        n = int(sys.argv[sys.argv.index("--many") + 1])
        for i in range(n):
            tracks.append((100 + i, "Filler %04d" % i, "Foton Decks", "8A", 120.0 + (i % 40) * 0.5, 200 + i % 300,
                           None, [1]))
    artists = sorted({t[2] for t in tracks})
    keys = sorted({t[3] for t in tracks if t[3]})
    aid = {a: i + 1 for i, a in enumerate(artists)}
    kid = {k: i + 1 for i, k in enumerate(keys)}
    rows = {0: [], 2: [], 5: [], 7: [], 8: []}
    for t in tracks:
        path = "/PIONEER/USBANLZ/P%03X/%08X/ANLZ0000.DAT" % (t[0] % 0x1000, 0x0001A000 + t[0])
        rows[0].append(track_row(t, aid[t[2]], kid.get(t[3], 0), path))
        anlz(t, out + path)
        os.makedirs(out + "/Contents", exist_ok=True)
        if audio and t[6] != "none":
            beeps(t, out + "/Contents/%s.mp3" % t[1], audio)
        else:
            open(out + "/Contents/%s.mp3" % t[1], "wb").close()
    rows[2] = [artist_row(aid[a], a) for a in artists]
    rows[5] = [key_row(kid[k], k) for k in keys]
    if "--many" not in sys.argv:
        rows[7] = [pl_tree_row(p) for p in PLAYLISTS]
        for p in PLAYLISTS:
            rows[8] += [pl_entry_row(i + 1, tr, p[0]) for i, tr in enumerate(p[5])]
    pages = [None]
    table = []
    for ptype in (0, 2, 5, 7, 8):
        ps = pages_for(rows[ptype], ptype, len(pages))
        table.append((ptype, len(pages), len(pages) + len(ps) - 1))
        pages += ps
    head = bytearray(PAGE)
    struct.pack_into("<IIIIII", head, 0, 0, PAGE, len(table), len(pages), 5, 1)
    for i, (ptype, first, last) in enumerate(table):
        struct.pack_into("<IIII", head, 28 + 16 * i, ptype, 0x3FFFFFF, first, last)
    pages[0] = bytes(head)
    os.makedirs(out + "/PIONEER/rekordbox", exist_ok=True)
    with open(out + "/PIONEER/rekordbox/export.pdb", "wb") as f:
        f.write(b"".join(pages))
    print("%s: %d tracks, %d pages" % (out, len(tracks), len(pages)))


if __name__ == "__main__":
    main()
