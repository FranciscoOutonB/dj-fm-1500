#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
# Copyright (C) 2026 Francisco Outón
"""The computer as DJ-FM 1500's USB drive: serves a rekordbox drive to an FM-1 connected over USB (SEQ off), sector by
sector over USB-MIDI SysEx (the protocol: app/pcdrive.c). For when there is no powered hub at hand.

  tools/fm1_drive.py SOURCE [--port NAME] [--kbps N]
    SOURCE  a mounted rekordbox USB drive (/Volumes/NAME) or any folder holding PIONEER/: an image is made of what the
            FM-1 reads (PIONEER/rekordbox/export.pdb, the ANLZ*.DAT and .EXT), FAT32, in app/build/fm1_drive/; the tracks'
            audio files are served from SOURCE as the FM-1 asks for them (by their path in the database)
            or a drive image (raw: .img, .dmg made with -format UDRW): no audio then, unless --files DIR
  --port   the FM-1's MIDI port (part of its name); else found as fm1_remote.py finds it
  --kbps N  every track converted to an MP3 of N kb/s first (ffmpeg; kept in app/build/fm1_drive/cache): for files
            the link is too slow for. Without it MP3s go as they are, other formats (AAC, WAV, AIFF, FLAC) at 192
  --files DIR  where the audio files are (default: SOURCE when it is a folder)
  --remote FILE  run fm1_remote.py's commands (tap, key, turn, wait, listen ...) as lines appended to FILE, over the
            same port (fm1_remote.py cannot open it while this runs); what the screen reader says is printed
  --trace  each audio request printed (time, handle, offset, sectors, a repeat marked)
  --frames FILE  (a test) write the frames for SOURCE's first sectors to FILE and stop: app/tests/pcdrive_test.c

Needs mido with python-rtmidi (as fm1_remote.py). Ctrl-C stops: the FM-1 is told the drive is gone.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import threading
import time
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
HDR = [0x7D, 0x46, 0x44]


def pack7(data):
    """512 bytes -> 586: each group of up to 7 bytes, a byte of their top bits (bit k: byte k), then their low 7 bits"""
    out = []
    for i in range(0, len(data), 7):
        g = data[i:i + 7]
        out.append(sum(((b >> 7) & 1) << k for k, b in enumerate(g)))
        out.extend(b & 0x7F for b in g)
    return out


def unpack7(data):
    """pack7's inverse"""
    out = bytearray()
    for i in range(0, len(data), 8):
        g = data[i:i + 8]
        out.extend(b | (((g[0] >> k) & 1) << 7) for k, b in enumerate(g[1:]))
    return bytes(out)


def b7(v, n=5):
    return [(v >> (7 * k)) & 0x7F for k in range(n)]


def hello(blocks):
    return HDR + [ord("H")] + b7(blocks)


def data_frame(tag, i, sector):
    return HDR + [ord("D"), tag, i] + pack7(sector)


def find_file(root, path):
    """the drive's path (as the database has it) under root: as it is, in either Unicode form, or without minding case"""
    rel = path.lstrip("/")
    for form in ("NFC", "NFD"):
        p = os.path.join(root, unicodedata.normalize(form, rel))
        if os.path.isfile(p):
            return p
    cur = root                              # case not minded, part by part (FAT does not)
    for part in rel.split("/"):
        try:
            names = os.listdir(cur)
        except OSError:
            return None
        want = unicodedata.normalize("NFC", part).casefold()
        hit = [n for n in names if unicodedata.normalize("NFC", n).casefold() == want]
        if not hit:
            return None
        cur = os.path.join(cur, hit[0])
    return cur if os.path.isfile(cur) else None


def playable(path, kbps):
    """the file to send: path itself (an MP3, no --kbps) or an MP3 of it made by ffmpeg (cached)"""
    if not kbps and path.lower().endswith(".mp3"):
        return path
    st = os.stat(path)
    key = hashlib.sha1(("%s|%d|%d|%s" % (path, st.st_size, int(st.st_mtime), kbps)).encode()).hexdigest()[:16]
    cache = os.path.join(ROOT, "app", "build", "fm1_drive", "cache")
    os.makedirs(cache, exist_ok=True)
    out = os.path.join(cache, key + ".mp3")
    if not os.path.isfile(out):
        tmp = out + ".part"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", path, "-map", "0:a:0", "-ar", "44100", "-ac", "2",
                        "-c:a", "libmp3lame", "-b:a", "%dk" % (kbps or 192), "-f", "mp3", tmp], check=True)
        os.replace(tmp, out)
    return out


def make_image(src):
    """the PIONEER files the FM-1 reads, copied into a FAT32 image (hdiutil); its path"""
    pdb = os.path.join(src, "PIONEER", "rekordbox", "export.pdb")
    if not os.path.isfile(pdb):
        raise SystemExit(f"fm1_drive: no rekordbox export in {src} (PIONEER/rekordbox/export.pdb)")
    work = os.path.join(ROOT, "app", "build", "fm1_drive")
    tree = os.path.join(work, "drive")
    img = os.path.join(work, "drive.dmg")
    anlz = os.path.join(src, "PIONEER", "USBANLZ")
    files = []
    for d, _, fs in os.walk(anlz):
        for f in fs:
            if f.startswith("ANLZ") and f.endswith((".DAT", ".EXT")) and not f.startswith("._"):
                files.append(os.path.join(d, f))
    st = os.stat(pdb)
    stamp = "%s %d %d %d %d\n" % (os.path.abspath(src), st.st_size, int(st.st_mtime), len(files),
                                   sum(os.path.getsize(f) for f in files))
    stamp_path = os.path.join(work, "drive.stamp")
    n = len(files)
    if os.path.isfile(img) and os.path.isfile(stamp_path) and open(stamp_path).read() == stamp:
        print(f"fm1_drive: image of {src} as last time (export.pdb and {n} analysis files)")
        return img                       # (the drive unchanged: its image kept, no copying)
    shutil.rmtree(tree, ignore_errors=True)   # (the converted audio in cache/ kept)
    for f in (img, stamp_path):
        if os.path.exists(f):
            os.remove(f)
    os.makedirs(os.path.join(tree, "PIONEER", "rekordbox"))
    shutil.copy2(pdb, os.path.join(tree, "PIONEER", "rekordbox", "export.pdb"))
    for f in files:
        rel = os.path.relpath(f, src)
        os.makedirs(os.path.join(tree, os.path.dirname(rel)), exist_ok=True)
        shutil.copy2(f, os.path.join(tree, rel))
    subprocess.run(["hdiutil", "create", "-quiet", "-srcfolder", tree, "-fs", "MS-DOS FAT32",
                    "-layout", "MBRSPUD",
                    "-format", "UDRW", "-volname", "FOTONDECK", img], check=True)
    with open(stamp_path, "w") as fh:
        fh.write(stamp)
    print(f"fm1_drive: image of {src}: export.pdb and {n} analysis files (.DAT, .EXT), {os.path.getsize(img) // 1024} KB")
    return img


def main(argv):
    port = frames = files = remote = None
    kbps = trace = 0
    args = []
    it = iter(argv)
    for a in it:
        if a == "--port":
            port = next(it, None)
        elif a == "--frames":
            frames = next(it, None)
        elif a == "--kbps":
            kbps = int(next(it, "0"))
        elif a == "--remote":
            remote = next(it, None)
        elif a == "--trace":
            trace = 1
        elif a == "--files":
            files = next(it, None)
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            args.append(a)
    if len(args) != 1:
        print(__doc__)
        return 2
    src = args[0]
    img = make_image(src) if os.path.isdir(src) else src
    if files is None and os.path.isdir(src):
        files = src
    disk = open(img, "rb")
    disk.seek(0, 2)
    blocks = disk.tell() // 512
    lock = threading.Lock()

    def sector(lba):
        with lock:
            disk.seek(lba * 512)
            s = disk.read(512)
        return s + bytes(512 - len(s))

    if frames:                           # the test's frames: a hello, then sectors 0..3 as request tag 5 asks them
        with open(frames, "w") as f:
            f.write(" ".join("%02X" % b for b in [0xF0] + hello(blocks) + [0xF7]) + "\n")
            for i in range(4):
                f.write(" ".join("%02X" % b for b in [0xF0] + data_frame(5, i, sector(i)) + [0xF7]) + "\n")
        return 0

    sys.path.insert(0, os.path.join(ROOT, "base", "tools"))
    import mido
    import fm1ports
    try:
        inp, out, name = fm1ports.connect(port, mido=mido)
    except LookupError as e:
        raise SystemExit(f"fm1_drive: {e}")
    print(f"fm1_drive: {blocks // 2048} MB on {name}. On the FM-1: SEQ off (the USB light dark), EDIT. Ctrl-C stops.")
    out_lock = threading.Lock()
    stats = {"reads": 0, "sectors": 0, "audio": 0}
    lba_log = open(os.environ["FM1_DRIVE_LBAS"], "w") if os.environ.get("FM1_DRIVE_LBAS") else None
    handles = {}                            # the FM-1's open files: handle -> (open file, size)
    next_h = [0]

    def send(data):
        with out_lock:
            out.send(mido.Message("sysex", data=data))

    def do_open(tag, path):
        h = size = 0
        try:
            f = find_file(files, path) if files else None
            if not f:
                print(f"fm1_drive: audio not found: {path}")
            else:
                name = os.path.basename(f)
                if not (not kbps and f.lower().endswith(".mp3")):
                    print(f"fm1_drive: converting {name} to MP3 ...")
                f = playable(f, kbps)
                next_h[0] = next_h[0] % 127 + 1
                h = next_h[0]
                old = handles.pop(h, None)
                if old:
                    old[0].close()
                fo = open(f, "rb")
                size = os.path.getsize(f)
                handles[h] = (fo, size, threading.Lock())
                print(f"fm1_drive: playing {name} ({size // 1024} KB)")
        except Exception as e:
            print(f"fm1_drive: audio failed: {path}: {e}")
            h = size = 0
        send(HDR + [ord("S"), tag, h] + b7(size))

    t_start = time.time()
    last_g = [None]
    g_req = [None]
    g_cv = threading.Condition()

    def g_loop():                        # the audio reads, the newest only, a frame at a time (a newer one stops it)
        while True:
            with g_cv:
                while not g_req[0]:
                    g_cv.wait()
                tag, fh, off, n = g_req[0]
                g_req[0] = None
            with fh[2]:
                fh[0].seek(off)
                data = fh[0].read(512 * n)
            data += bytes(512 * n - len(data))
            for i in range(n):
                if g_req[0]:
                    break
                send(data_frame(tag, i, data[512 * i:512 * i + 512]))
                stats["audio"] += 512
    threading.Thread(target=g_loop, daemon=True).start()

    def on_msg(m):
        try:
            on_msg2(m)
        except Exception as e:           # (mido's callback thread drops an exception unseen)
            print(f"fm1_drive: a message failed: {e!r}")

    def on_msg2(m):
        d = list(m.data) if m.type == "sysex" else []
        if trace and len(d) > 3 and d[:3] == HDR and d[3] not in (ord("R"), ord("G")):
            print(f"fm1_drive: {time.time() - t_start:8.3f} {chr(d[3])} frame, {len(d)} bytes")
        if remote and len(d) > 5 and d[:3] == [0x7D, 0x53, 0x52] and d[3] == 16:
            print("fm1_drive: said:", bytes(d[5:]).decode("latin1", "replace"))
            return
        if len(d) > 5 and d[:4] == HDR + [ord("O")]:
            path = unpack7(bytes(d[5:])).decode("utf-8", "replace")
            threading.Thread(target=do_open, args=(d[4], path), daemon=True).start()
            return
        if len(d) == 12 and d[:4] == HDR + [ord("G")]:
            tag, h, n = d[4], d[5], d[11]
            off = sum(v << (7 * k) for k, v in enumerate(d[6:11]))
            fh = handles.get(h)
            if trace:
                key = (h, off, n)
                print(f"fm1_drive: {time.time() - t_start:8.3f} G tag {tag:3d} h {h} off {off:9d} n {n:2d}"
                      f"{' REPEAT' if key == last_g[0] else ''}")
                last_g[0] = key
            if not fh:
                return
            with g_cv:                   # (the FM-1 has one audio read on its way: a new one makes the last one moot)
                g_req[0] = (tag, fh, off, min(n, 16))
                g_cv.notify()
            return
        if len(d) == 11 and d[:4] == HDR + [ord("R")]:
            tag, n = d[4], d[10]
            lba = sum(v << (7 * k) for k, v in enumerate(d[5:10]))
            if lba_log:                  # (FM1_DRIVE_LBAS=FILE: each sector read, for finding which file it is)
                lba_log.write("%.3f %d %d\n" % (time.time(), lba, n))
                lba_log.flush()
            for i in range(min(n, 16)):
                send(data_frame(tag, i, sector(lba + i)))
            stats["reads"] += 1
            stats["sectors"] += n

    inp.callback = on_msg
    if remote:
        import fm1_remote

        def remote_loop():
            r = fm1_remote.FM1.__new__(fm1_remote.FM1)   # (the port this one holds: no second connect)
            r.mido, r.inp, r.out, r.name = mido, inp, out, name
            r.btn = r.keys = 0
            r.listening = False
            r.elf = None
            real = r.sysex
            r.sysex = lambda data: send(data)
            del real
            open(remote, "a").close()
            with open(remote) as f:
                f.seek(0, 2)
                while True:
                    line = f.readline()
                    if not line:
                        time.sleep(0.1)
                        continue
                    words = line.split()
                    if not words:
                        continue
                    print("fm1_drive: remote:", line.strip())
                    try:
                        if words[0] == "wait":   # (no frames to read here: the callback has the port)
                            time.sleep(int(words[1]) / 1000)
                        elif words[0] == "listen":
                            send([0x7D, 0x53, 0x52, 1, 1])
                        else:
                            r.run(words)
                    except Exception as e:
                        print("fm1_drive: remote failed:", e)
        threading.Thread(target=remote_loop, daemon=True).start()
    try:
        t = 0
        while True:
            send(hello(blocks))
            time.sleep(1)
            t += 1
            if t % 5 == 0 and (stats["reads"] or stats["audio"]):
                print(f"fm1_drive: {stats['sectors'] // 2} KB read ({stats['reads']} requests), "
                      f"audio {stats['audio'] // 5 // 1024} KB/s")
                stats["reads"] = stats["sectors"] = stats["audio"] = 0
    except KeyboardInterrupt:
        pass
    finally:
        try:
            send(HDR + [ord("X")])
        finally:
            inp.close()
            out.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
