#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# The dbserver (app/dbsrv.c) against Foton's own client: app/tests/dbsrv_test.c serves a made-up track over TCP on
# 127.0.0.1, tools/dbsrv_client.swift (compiled with Foton's DBServer.swift, $FOTON default ~/foton) reads it, and its
# output is compared with app/tests/dbsrv/expected.out.
set -e
cd "$(dirname "$0")/.."
OUT=app/build/dbsrv
mkdir -p "$OUT"
FOTON="${FOTON:-$HOME/foton}"
C="$FOTON/Sources/FotonCore"
cc -O1 -g -std=c99 -Wall -Wextra -fsanitize=address,undefined -Iapp app/tests/dbsrv_test.c app/dbsrv.c app/deck.c \
    app/djl.c -o "$OUT/dbsrv_test"
if [ ! -x "$OUT/client" ] || [ tools/dbsrv_client.swift -nt "$OUT/client" ] || [ "$C/DBServer.swift" -nt "$OUT/client" ]; then
    swiftc -O -module-name FotonCore -parse-as-library -emit-library -static -emit-module -module-link-name FotonCore \
        -o "$OUT/libFotonCore.a" -emit-module-path "$OUT/FotonCore.swiftmodule" \
        "$C/DJLink.swift" "$C/DJLinkEncode.swift" "$C/DJLinkControl.swift" "$C/SongStructure.swift" \
        "$C/DBServer.swift" "$C/TimeEngine.swift" "$C/RekordboxPDB.swift" "$C/RekordboxANLZ.swift" 2>&1 | grep -v warning || true
    swiftc -O -parse-as-library -I "$OUT" -L "$OUT" -lFotonCore tools/dbsrv_client.swift -o "$OUT/client"
fi
PORT=22523
"$OUT/dbsrv_test" $PORT > "$OUT/server.log" 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
sleep 0.5
"$OUT/client" $PORT > "$OUT/client.out" 2>&1 || true
if cmp -s "$OUT/client.out" app/tests/dbsrv/expected.out; then
    echo "  ok    dbserver: Foton's client reads the track ($(wc -l < "$OUT/client.out" | tr -d ' ') lines)"
else
    echo "  FAIL  dbserver: diff app/tests/dbsrv/expected.out $OUT/client.out"
    diff app/tests/dbsrv/expected.out "$OUT/client.out" || true
    cat "$OUT/server.log"
    exit 1
fi
