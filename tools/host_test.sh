#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# The host simulator's scripts (app/tests/host/*.txt), after the drive images (tools/fat_test.sh); screenshots and
# the packets sent (netlog) in app/build/host/out/NAME/.
set -e
cd "$(dirname "$0")/.."
tools/fat_test.sh
./build.sh --host >/dev/null
fail=0
for s in app/tests/host/*.txt; do
    n=$(basename "$s" .txt)
    mkdir -p "app/build/host/out/$n"
    app/build/host/fotondeck_host "$s" "app/build/host/out/$n" || fail=1
done
python3 tools/mixer_check.py app/build/host/out/mixer/mixer.wav || fail=1
exit $fail
