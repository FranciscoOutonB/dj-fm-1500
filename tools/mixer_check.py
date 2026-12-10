#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""app/tests/host/mixer.txt's recording: the loudest sample of each 2 s part, against the first part's (dB)"""
import math
import struct
import sys
import wave

w = wave.open(sys.argv[1])
rate, n, ch = w.getframerate(), w.getnframes(), w.getnchannels()
xs = struct.unpack("<%dh" % (n * ch), w.readframes(n))[::ch]
parts = ["flat", "fader 1 down", "crossfader to 2", "MID killed", "low-pass", "flat again"]
want = [(0, 0), (None, -40), (None, -40), (None, -10), (None, -15), (-1, 1)]
win = [(0.3, 1.9), (2.6, 3.9), (4.8, 5.8), (6.3, 7.8), (9.0, 10.2), (10.5, 12.1)]   # (the script's parts, as they fall)
ref = None
bad = 0
for i, name in enumerate(parts):
    seg = xs[int(win[i][0] * rate):int(win[i][1] * rate)]
    peak = max((abs(x) for x in seg), default=0)
    if ref is None:
        ref = peak or 1
    db = 20 * math.log10(peak / ref) if peak else -99
    lo, hi = want[i]
    ok = (lo is None or db >= lo) and db <= hi
    bad += not ok
    print("%-4s %-18s peak %6d  %+6.1f dB" % ("ok" if ok else "FAIL", name, peak, db))
sys.exit(1 if bad else 0)
