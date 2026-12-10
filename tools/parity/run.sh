#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# fm1-decks against Foton, byte for byte. Each scenario (app/tests/parity/NAME.txt) runs through the firmware's C
# (app/tests/parity.c) and is compared with Foton's reference output (app/tests/parity/expected/NAME.out).
#   tools/parity/run.sh            compare with the kept reference
#   tools/parity/run.sh --foton    make the reference again from Foton's sources first ($FOTON, default ~/foton):
#                                  tools/parity/foton_gen.swift compiled with Sources/FotonCore's packet, simulator and
#                                  rekordbox files
set -e
cd "$(dirname "$0")/../.."
OUT=app/build/parity
mkdir -p "$OUT"
FOTON="${FOTON:-$HOME/foton}"
USB="$OUT/usb"
rm -rf "$USB"
python3 tools/make_export.py "$USB" >/dev/null
cc -O2 -std=c99 -Wall -Wextra -Iapp app/tests/parity.c app/djl.c app/deck.c app/pdb.c app/anlz.c app/fat.c \
    -o "$OUT/parity"
if [ "$1" = "--foton" ]; then
    C="$FOTON/Sources/FotonCore"
    swiftc -O -module-name FotonCore -parse-as-library -o "$OUT/foton_gen" "$C/DJLink.swift" "$C/DJLinkEncode.swift" \
        "$C/DJLinkControl.swift" "$C/SongStructure.swift" "$C/DBServer.swift" "$C/TimeEngine.swift" \
        "$C/RekordboxPDB.swift" "$C/RekordboxANLZ.swift" tools/parity/foton_gen.swift
    echo "reference: Foton at $(git -C "$FOTON" rev-parse --short HEAD 2>/dev/null || echo ?) ($FOTON)"
fi
fail=0
for s in app/tests/parity/*.txt; do
    n=$(basename "$s" .txt)
    sed "s|\$USB|$USB|g" "$s" > "$OUT/$n.txt"
    if [ "$1" = "--foton" ]; then
        "$OUT/foton_gen" "$OUT/$n.txt" > "app/tests/parity/expected/$n.out"
    fi
    "$OUT/parity" "$OUT/$n.txt" > "$OUT/$n.out"
    lines=$(wc -l < "$OUT/$n.out" | tr -d ' ')
    if cmp -s "$OUT/$n.out" "app/tests/parity/expected/$n.out"; then
        echo "  ok    $n: $lines lines, the same as Foton's"
    else
        echo "  FAIL  $n: differs from Foton's (diff app/tests/parity/expected/$n.out $OUT/$n.out)"
        diff "app/tests/parity/expected/$n.out" "$OUT/$n.out" | head -20
        fail=1
    fi
done
exit $fail
